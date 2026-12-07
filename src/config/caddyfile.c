#include "janus/config/caddyfile.h"

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "janus/config/config.h"

enum {
    JANUS_CADDY_TOKEN_CAP = 4096,
};

typedef enum janus_caddy_token_type {
    JANUS_CADDY_TOKEN_EOF = 0,
    JANUS_CADDY_TOKEN_NEWLINE,
    JANUS_CADDY_TOKEN_VALUE,
    JANUS_CADDY_TOKEN_LBRACE,
    JANUS_CADDY_TOKEN_RBRACE,
} janus_caddy_token_type_t;

typedef struct janus_caddy_token {
    janus_caddy_token_type_t type;
    char text[JANUS_CADDY_TOKEN_CAP];
    size_t length;
    size_t line;
    size_t column;
} janus_caddy_token_t;

typedef struct janus_caddy_parser {
    const char *data;
    size_t length;
    size_t position;
    size_t line;
    size_t column;
    bool has_peek;
    janus_caddy_token_t peek;
    janus_buffer_t *output;
    janus_error_t *error;
} janus_caddy_parser_t;

static int janus_caddy_fail(janus_caddy_parser_t *parser, size_t line, size_t column,
                            const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 4, 5)))
#endif
    ;

static int janus_caddy_fail(janus_caddy_parser_t *parser, size_t line, size_t column,
                            const char *format, ...) {
    va_list args;

    if (parser->error != NULL) {
        char detail[160];

        detail[0] = '\0';
        if (format != NULL) {
            va_start(args, format);
            (void)vsnprintf(detail, sizeof(detail), format, args);
            va_end(args);
        }
        parser->error->code = -EINVAL;
        parser->error->file = __FILE__;
        parser->error->line = __LINE__;
        (void)snprintf(parser->error->message, sizeof(parser->error->message),
                       "line %zu, column %zu: %s", line, column, detail);
    }
    return -1;
}

static int janus_caddy_append(janus_caddy_parser_t *parser, const char *data, size_t length) {
    int result = janus_buffer_append(parser->output, data, length);
    if (result != 0) {
        (void)janus_caddy_fail(parser, parser->line, parser->column, "out of memory building JSON");
    }
    return result;
}

static int janus_caddy_appendf(janus_caddy_parser_t *parser, const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

static int janus_caddy_appendf(janus_caddy_parser_t *parser, const char *format, ...) {
    char buffer[256];
    va_list args;
    int written;

    va_start(args, format);
    written = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        return janus_caddy_fail(parser, parser->line, parser->column, "value too long");
    }
    return janus_caddy_append(parser, buffer, (size_t)written);
}

static int janus_caddy_append_string(janus_caddy_parser_t *parser, const char *data,
                                     size_t length) {
    int result = janus_json_write_string(parser->output, data, length);
    if (result != 0) {
        (void)janus_caddy_fail(parser, parser->line, parser->column,
                               "out of memory building JSON string");
    }
    return result;
}

static int janus_caddy_tokenize(janus_caddy_parser_t *parser, janus_caddy_token_t *out) {
    for (;;) {
        while (parser->position < parser->length) {
            char byte = parser->data[parser->position];

            if (byte == ' ' || byte == '\t' || byte == '\r') {
                parser->position++;
                parser->column++;
            } else if (byte == '#') {
                while (parser->position < parser->length &&
                       parser->data[parser->position] != '\n') {
                    parser->position++;
                    parser->column++;
                }
            } else {
                break;
            }
        }

        if (parser->position >= parser->length) {
            out->type = JANUS_CADDY_TOKEN_EOF;
            out->length = 0;
            out->line = parser->line;
            out->column = parser->column;
            return 0;
        }

        {
            char byte = parser->data[parser->position];

            out->line = parser->line;
            out->column = parser->column;

            if (byte == '\n') {
                parser->position++;
                out->type = JANUS_CADDY_TOKEN_NEWLINE;
                out->length = 0;
                parser->line++;
                parser->column = 1;
                return 0;
            }
            if (byte == '{') {
                parser->position++;
                parser->column++;
                out->type = JANUS_CADDY_TOKEN_LBRACE;
                out->length = 0;
                return 0;
            }
            if (byte == '}') {
                parser->position++;
                parser->column++;
                out->type = JANUS_CADDY_TOKEN_RBRACE;
                out->length = 0;
                return 0;
            }
            if (byte == '"') {
                size_t length = 0;

                parser->position++;
                parser->column++;
                while (parser->position < parser->length) {
                    char current = parser->data[parser->position];

                    if (current == '"') {
                        parser->position++;
                        parser->column++;
                        out->text[length] = '\0';
                        out->length = length;
                        out->type = JANUS_CADDY_TOKEN_VALUE;
                        return 0;
                    }
                    if (current == '\n') {
                        return janus_caddy_fail(parser, parser->line, parser->column,
                                                "unterminated quoted string");
                    }
                    if (current == '\\') {
                        parser->position++;
                        parser->column++;
                        if (parser->position >= parser->length) {
                            return janus_caddy_fail(parser, parser->line, parser->column,
                                                    "truncated escape");
                        }
                        current = parser->data[parser->position];
                        if (current == 'n') {
                            current = '\n';
                        } else if (current == 'r') {
                            current = '\r';
                        } else if (current == 't') {
                            current = '\t';
                        }
                    }
                    if (length + 1u >= JANUS_CADDY_TOKEN_CAP) {
                        return janus_caddy_fail(parser, out->line, out->column, "token too long");
                    }
                    out->text[length++] = current;
                    parser->position++;
                    parser->column++;
                }
                return janus_caddy_fail(parser, parser->line, parser->column,
                                        "unterminated quoted string");
            }

            {
                size_t length = 0;

                while (parser->position < parser->length) {
                    char current = parser->data[parser->position];

                    if (current == ' ' || current == '\t' || current == '\r' || current == '\n' ||
                        current == '{' || current == '}' || current == '#' || current == '"') {
                        break;
                    }
                    if (current == '\\') {
                        parser->position++;
                        parser->column++;
                        if (parser->position >= parser->length) {
                            return janus_caddy_fail(parser, parser->line, parser->column,
                                                    "truncated escape");
                        }
                        current = parser->data[parser->position];
                    }
                    if (length + 1u >= JANUS_CADDY_TOKEN_CAP) {
                        return janus_caddy_fail(parser, out->line, out->column, "token too long");
                    }
                    out->text[length++] = current;
                    parser->position++;
                    parser->column++;
                }
                out->text[length] = '\0';
                out->length = length;
                out->type = JANUS_CADDY_TOKEN_VALUE;
                return 0;
            }
        }
    }
}

static int janus_caddy_peek(janus_caddy_parser_t *parser, janus_caddy_token_t *out) {
    if (!parser->has_peek) {
        if (janus_caddy_tokenize(parser, &parser->peek) != 0) {
            return -1;
        }
        parser->has_peek = true;
    }
    *out = parser->peek;
    return 0;
}

static int janus_caddy_next(janus_caddy_parser_t *parser, janus_caddy_token_t *out) {
    if (parser->has_peek) {
        *out = parser->peek;
        parser->has_peek = false;
        return 0;
    }
    return janus_caddy_tokenize(parser, out);
}

static const char *janus_caddy_token_name(janus_caddy_token_type_t type) {
    switch (type) {
        case JANUS_CADDY_TOKEN_EOF:
            return "end of file";
        case JANUS_CADDY_TOKEN_NEWLINE:
            return "newline";
        case JANUS_CADDY_TOKEN_VALUE:
            return "value";
        case JANUS_CADDY_TOKEN_LBRACE:
            return "'{'";
        case JANUS_CADDY_TOKEN_RBRACE:
            return "'}'";
        default:
            return "token";
    }
}

static int janus_caddy_expect(janus_caddy_parser_t *parser, janus_caddy_token_type_t type,
                              janus_caddy_token_t *out) {
    if (janus_caddy_next(parser, out) != 0) {
        return -1;
    }
    if (out->type != type) {
        return janus_caddy_fail(parser, out->line, out->column, "expected %s, got %s",
                                janus_caddy_token_name(type), janus_caddy_token_name(out->type));
    }
    return 0;
}

static int janus_caddy_skip_newlines(janus_caddy_parser_t *parser) {
    for (;;) {
        janus_caddy_token_t token;

        if (janus_caddy_peek(parser, &token) != 0) {
            return -1;
        }
        if (token.type != JANUS_CADDY_TOKEN_NEWLINE) {
            return 0;
        }
        if (janus_caddy_next(parser, &token) != 0) {
            return -1;
        }
    }
}

static int janus_caddy_read_value(janus_caddy_parser_t *parser, janus_caddy_token_t *out,
                                  bool required) {
    janus_caddy_token_t token;

    if (janus_caddy_peek(parser, &token) != 0) {
        return -1;
    }
    if (token.type != JANUS_CADDY_TOKEN_VALUE) {
        if (required) {
            (void)janus_caddy_fail(parser, token.line, token.column, "expected value");
            return -1;
        }
        return 0;
    }
    if (janus_caddy_next(parser, out) != 0) {
        return -1;
    }
    return 1;
}

static int janus_caddy_consume_line_end(janus_caddy_parser_t *parser) {
    janus_caddy_token_t token;

    if (janus_caddy_peek(parser, &token) != 0) {
        return -1;
    }
    if (token.type == JANUS_CADDY_TOKEN_NEWLINE) {
        return janus_caddy_next(parser, &token);
    }
    if (token.type == JANUS_CADDY_TOKEN_RBRACE || token.type == JANUS_CADDY_TOKEN_EOF) {
        return 0;
    }
    if (token.type == JANUS_CADDY_TOKEN_LBRACE) {
        return janus_caddy_fail(parser, token.line, token.column, "unexpected block");
    }
    return janus_caddy_fail(parser, token.line, token.column, "unexpected argument");
}

static int janus_caddy_copy_token(janus_caddy_parser_t *parser, const janus_caddy_token_t *token,
                                  char *destination, size_t capacity, size_t *out_length) {
    if (token->length + 1u > capacity) {
        return janus_caddy_fail(parser, token->line, token->column, "value too long");
    }
    memcpy(destination, token->text, token->length);
    destination[token->length] = '\0';
    *out_length = token->length;
    return 0;
}

static int janus_caddy_write_match_prefix(janus_caddy_parser_t *parser, const char *host,
                                          size_t host_len, const char *path, size_t path_len) {
    bool first = true;

    if (host_len == 0 && path_len == 0) {
        return 0;
    }

    if (janus_caddy_append(parser, "\"match\":[{", sizeof("\"match\":[{") - 1u) != 0) {
        return -1;
    }
    if (host_len > 0) {
        if (janus_caddy_append(parser, "\"host\":[", sizeof("\"host\":[") - 1u) != 0 ||
            janus_caddy_append_string(parser, host, host_len) != 0 ||
            janus_caddy_append(parser, "]", sizeof("]") - 1u) != 0) {
            return -1;
        }
        first = false;
    }
    if (path_len > 0) {
        if (!first && janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
            return -1;
        }
        if (janus_caddy_append(parser, "\"path\":[", sizeof("\"path\":[") - 1u) != 0 ||
            janus_caddy_append_string(parser, path, path_len) != 0 ||
            janus_caddy_append(parser, "]", sizeof("]") - 1u) != 0) {
            return -1;
        }
    }
    return janus_caddy_append(parser, "}],", sizeof("}],") - 1u);
}

static int janus_caddy_parse_respond(janus_caddy_parser_t *parser, bool *first_route,
                                     const char *host, size_t host_len, const char *path,
                                     size_t path_len) {
    janus_caddy_token_t body;
    janus_caddy_token_t status_token;
    bool has_body;
    bool has_status;
    int status = 200;

    {
        int read_result = janus_caddy_read_value(parser, &body, false);

        if (read_result < 0) {
            return -1;
        }
        has_body = read_result == 1;
    }
    {
        int read_result = janus_caddy_read_value(parser, &status_token, false);

        if (read_result < 0) {
            return -1;
        }
        has_status = read_result == 1;
    }

    if (has_status) {
        size_t index;

        status = 0;
        for (index = 0; index < status_token.length; index++) {
            unsigned char byte = (unsigned char)status_token.text[index];

            if (byte < '0' || byte > '9') {
                return janus_caddy_fail(parser, status_token.line, status_token.column,
                                        "invalid status");
            }
            status = (status * 10) + (int)(byte - '0');
            if (status > 999) {
                return janus_caddy_fail(parser, status_token.line, status_token.column,
                                        "invalid status");
            }
        }
        if (status < 200 || status > 599) {
            return janus_caddy_fail(parser, status_token.line, status_token.column,
                                    "invalid status");
        }
    }

    if (janus_caddy_consume_line_end(parser) != 0) {
        return -1;
    }

    if (!*first_route) {
        if (janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
            return -1;
        }
    }
    *first_route = false;

    if (janus_caddy_append(parser, "{", sizeof("{") - 1u) != 0 ||
        janus_caddy_write_match_prefix(parser, host, host_len, path, path_len) != 0 ||
        janus_caddy_append(parser, "\"handle\":[{\"handler\":\"respond\",\"body\":",
                           sizeof("\"handle\":[{\"handler\":\"respond\",\"body\":") - 1u) != 0 ||
        janus_caddy_append_string(parser, has_body ? body.text : "", has_body ? body.length : 0) !=
            0 ||
        janus_caddy_appendf(parser, ",\"status\":%d}]}", status) != 0) {
        return -1;
    }

    return 0;
}

static int janus_caddy_parse_reverse_proxy(janus_caddy_parser_t *parser, bool *first_route,
                                           const char *host, size_t host_len, const char *path,
                                           size_t path_len) {
    janus_caddy_token_t upstream;
    janus_caddy_token_t token;
    char policy[32] = "round_robin";
    char retries[16] = "0";
    char retry_delay_ms[16] = "0";
    char retry_backoff[8] = "off";
    char health_uri[2048] = "";
    char health_interval_ms[16] = "10000";
    char health_timeout_ms[16] = "2000";
    size_t retries_len = 1;
    size_t retry_delay_len = 1;
    size_t retry_backoff_len = 3;
    size_t health_uri_len = 0;
    size_t health_interval_len = 5;
    size_t health_timeout_len = 4;
    bool has_health_uri = false;
    bool first_upstream = true;
    bool has_upstream;

    {
        int read_result = janus_caddy_read_value(parser, &upstream, true);

        if (read_result < 0) {
            return -1;
        }
        has_upstream = read_result == 1;
    }
    if (!has_upstream) {
        return janus_caddy_fail(parser, parser->line, parser->column, "expected upstream");
    }

    if (!*first_route) {
        if (janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
            return -1;
        }
    }
    *first_route = false;

    if (janus_caddy_append(parser, "{", sizeof("{") - 1u) != 0 ||
        janus_caddy_write_match_prefix(parser, host, host_len, path, path_len) != 0 ||
        janus_caddy_append(parser, "\"handle\":[{\"handler\":\"reverse_proxy\",\"upstreams\":[",
                           sizeof("\"handle\":[{\"handler\":\"reverse_proxy\",\"upstreams\":[") -
                               1u) != 0) {
        return -1;
    }

    for (;;) {
        const char *address = upstream.text;
        size_t address_len = upstream.length;
        bool tls = false;
        bool h2c = false;

        if (address_len > 8u && memcmp(address, "https://", 8) == 0) {
            address += 8;
            address_len -= 8u;
            tls = true;
        } else if (address_len > 7u && memcmp(address, "http://", 7) == 0) {
            address += 7;
            address_len -= 7u;
        } else if (address_len > 6u && memcmp(address, "h2c://", 6) == 0) {
            address += 6;
            address_len -= 6u;
            h2c = true;
        }

        if (!first_upstream && janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
            return -1;
        }
        first_upstream = false;
        if (janus_caddy_append(parser, "{\"address\":", sizeof("{\"address\":") - 1u) != 0 ||
            janus_caddy_append_string(parser, address, address_len) != 0 ||
            (tls &&
             janus_caddy_append(parser, ",\"tls\":true", sizeof(",\"tls\":true") - 1u) != 0) ||
            (h2c &&
             janus_caddy_append(parser, ",\"h2c\":true", sizeof(",\"h2c\":true") - 1u) != 0) ||
            janus_caddy_append(parser, "}", sizeof("}") - 1u) != 0) {
            return -1;
        }
        {
            int read_result = janus_caddy_read_value(parser, &upstream, false);

            if (read_result < 0) {
                return -1;
            }
            if (read_result != 1) {
                break;
            }
        }
    }

    if (janus_caddy_peek(parser, &token) != 0) {
        return -1;
    }
    if (token.type == JANUS_CADDY_TOKEN_LBRACE) {
        if (janus_caddy_next(parser, &token) != 0) {
            return -1;
        }
        for (;;) {
            janus_caddy_token_t key;
            janus_caddy_token_t value;

            if (janus_caddy_skip_newlines(parser) != 0) {
                return -1;
            }
            if (janus_caddy_peek(parser, &token) != 0) {
                return -1;
            }
            if (token.type == JANUS_CADDY_TOKEN_RBRACE) {
                if (janus_caddy_next(parser, &token) != 0) {
                    return -1;
                }
                break;
            }
            if (token.type != JANUS_CADDY_TOKEN_VALUE) {
                return janus_caddy_fail(parser, token.line, token.column,
                                        "expected reverse_proxy option");
            }
            if (janus_caddy_next(parser, &key) != 0) {
                return -1;
            }
            if (key.length == 9 && memcmp(key.text, "lb_policy", 9) == 0) {
                size_t policy_len = 0;

                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, policy, sizeof(policy), &policy_len) !=
                    0) {
                    return -1;
                }
            } else if (key.length == 10 && memcmp(key.text, "lb_retries", 10) == 0) {
                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, retries, sizeof(retries),
                                           &retries_len) != 0) {
                    return -1;
                }
            } else if (key.length == 17 && memcmp(key.text, "lb_retry_delay_ms", 17) == 0) {
                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, retry_delay_ms, sizeof(retry_delay_ms),
                                           &retry_delay_len) != 0) {
                    return -1;
                }
            } else if (key.length == 16 && memcmp(key.text, "lb_retry_backoff", 16) == 0) {
                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, retry_backoff, sizeof(retry_backoff),
                                           &retry_backoff_len) != 0) {
                    return -1;
                }
            } else if (key.length == 10 && memcmp(key.text, "health_uri", 10) == 0) {
                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, health_uri, sizeof(health_uri),
                                           &health_uri_len) != 0) {
                    return -1;
                }
                has_health_uri = true;
            } else if (key.length == 18 && memcmp(key.text, "health_interval_ms", 18) == 0) {
                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, health_interval_ms,
                                           sizeof(health_interval_ms), &health_interval_len) != 0) {
                    return -1;
                }
            } else if (key.length == 17 && memcmp(key.text, "health_timeout_ms", 17) == 0) {
                if (janus_caddy_read_value(parser, &value, true) != 1) {
                    return -1;
                }
                if (janus_caddy_copy_token(parser, &value, health_timeout_ms,
                                           sizeof(health_timeout_ms), &health_timeout_len) != 0) {
                    return -1;
                }
            } else {
                return janus_caddy_fail(parser, key.line, key.column,
                                        "unknown reverse_proxy option '%.*s'", (int)key.length,
                                        key.text);
            }
            if (janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        }
    }

    if (janus_caddy_consume_line_end(parser) != 0) {
        return -1;
    }

    if (janus_caddy_append(parser, "],\"lb_policy\":", sizeof("],\"lb_policy\":") - 1u) != 0 ||
        janus_caddy_append_string(parser, policy, strlen(policy)) != 0 ||
        janus_caddy_append(parser, ",\"retries\":", sizeof(",\"retries\":") - 1u) != 0 ||
        janus_caddy_append(parser, retries, retries_len) != 0 ||
        janus_caddy_append(parser, ",\"retry_delay_ms\":", sizeof(",\"retry_delay_ms\":") - 1u) !=
            0 ||
        janus_caddy_append(parser, retry_delay_ms, retry_delay_len) != 0) {
        return -1;
    }
    {
        bool backoff;

        if (retry_backoff_len == 2 && memcmp(retry_backoff, "on", 2) == 0) {
            backoff = true;
        } else if (retry_backoff_len == 3 && memcmp(retry_backoff, "off", 3) == 0) {
            backoff = false;
        } else if (retry_backoff_len == 4 && memcmp(retry_backoff, "true", 4) == 0) {
            backoff = true;
        } else if (retry_backoff_len == 5 && memcmp(retry_backoff, "false", 5) == 0) {
            backoff = false;
        } else {
            return janus_caddy_fail(parser, parser->line, parser->column,
                                    "lb_retry_backoff must be on or off");
        }
        if (janus_caddy_append(parser, ",\"retry_backoff\":", sizeof(",\"retry_backoff\":") - 1u) !=
                0 ||
            janus_caddy_append(parser, backoff ? "true" : "false", backoff ? 4u : 5u) != 0) {
            return -1;
        }
    }
    if (has_health_uri) {
        if (janus_caddy_append(parser, ",\"health_uri\":", sizeof(",\"health_uri\":") - 1u) != 0 ||
            janus_caddy_append_string(parser, health_uri, health_uri_len) != 0 ||
            janus_caddy_append(
                parser, ",\"health_interval_ms\":", sizeof(",\"health_interval_ms\":") - 1u) != 0 ||
            janus_caddy_append(parser, health_interval_ms, health_interval_len) != 0 ||
            janus_caddy_append(
                parser, ",\"health_timeout_ms\":", sizeof(",\"health_timeout_ms\":") - 1u) != 0 ||
            janus_caddy_append(parser, health_timeout_ms, health_timeout_len) != 0) {
            return -1;
        }
    }
    if (janus_caddy_append(parser, "}]}", sizeof("}]}") - 1u) != 0) {
        return -1;
    }

    return 0;
}

enum {
    JANUS_CADDY_TLS_MAX_CERTS = 8,
    JANUS_CADDY_TLS_MAX_NAMES = 8,
    JANUS_CADDY_TLS_NAME_CAP = 256,
    JANUS_CADDY_TLS_PATH_CAP = 2048,
};

typedef struct janus_caddy_tls_cert {
    char cert[JANUS_CADDY_TLS_PATH_CAP];
    size_t cert_len;
    char key[JANUS_CADDY_TLS_PATH_CAP];
    size_t key_len;
    char names[JANUS_CADDY_TLS_MAX_NAMES][JANUS_CADDY_TLS_NAME_CAP];
    size_t name_lens[JANUS_CADDY_TLS_MAX_NAMES];
    size_t name_count;
} janus_caddy_tls_cert_t;

static int janus_caddy_parse_site(janus_caddy_parser_t *parser, const char *listen,
                                  size_t listen_len, const char *host, size_t host_len,
                                  const char *path, size_t path_len, bool *first_server) {
    janus_caddy_token_t token;
    janus_caddy_tls_cert_t tls_certs[JANUS_CADDY_TLS_MAX_CERTS];
    size_t tls_cert_count = 0;
    char tls_client_auth[32] = "";
    size_t tls_client_auth_len = 0;
    char tls_client_ca[JANUS_CADDY_TLS_PATH_CAP] = "";
    size_t tls_client_ca_len = 0;
    char tls_client_crl[JANUS_CADDY_TLS_PATH_CAP] = "";
    size_t tls_client_crl_len = 0;
    char tls_verify_depth[16] = "";
    size_t tls_verify_depth_len = 0;
    bool first_route = true;
    bool has_tls = false;

    memset(tls_certs, 0, sizeof(tls_certs));

    if (janus_caddy_skip_newlines(parser) != 0) {
        return -1;
    }
    if (janus_caddy_expect(parser, JANUS_CADDY_TOKEN_LBRACE, &token) != 0) {
        return -1;
    }

    if (!*first_server && janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
        return -1;
    }
    *first_server = false;

    if (janus_caddy_append(parser, "{\"listen\":[", sizeof("{\"listen\":[") - 1u) != 0 ||
        janus_caddy_append_string(parser, listen, listen_len) != 0 ||
        janus_caddy_append(parser, "],\"routes\":[", sizeof("],\"routes\":[") - 1u) != 0) {
        return -1;
    }

    for (;;) {
        if (janus_caddy_skip_newlines(parser) != 0) {
            return -1;
        }
        if (janus_caddy_peek(parser, &token) != 0) {
            return -1;
        }
        if (token.type == JANUS_CADDY_TOKEN_RBRACE) {
            if (janus_caddy_next(parser, &token) != 0) {
                return -1;
            }
            break;
        }
        if (token.type == JANUS_CADDY_TOKEN_EOF) {
            return janus_caddy_fail(parser, token.line, token.column, "missing '}'");
        }
        if (token.type != JANUS_CADDY_TOKEN_VALUE) {
            return janus_caddy_fail(parser, token.line, token.column, "expected directive");
        }
        if (janus_caddy_next(parser, &token) != 0) {
            return -1;
        }

        if (token.length == 7 && memcmp(token.text, "respond", 7) == 0) {
            if (janus_caddy_parse_respond(parser, &first_route, host, host_len, path, path_len) !=
                0) {
                return -1;
            }
        } else if (token.length == 13 && memcmp(token.text, "reverse_proxy", 13) == 0) {
            if (janus_caddy_parse_reverse_proxy(parser, &first_route, host, host_len, path,
                                                path_len) != 0) {
                return -1;
            }
        } else if (token.length == 3 && memcmp(token.text, "tls", 3) == 0) {
            janus_caddy_token_t cert;
            janus_caddy_token_t key;
            janus_caddy_tls_cert_t *entry;

            if (tls_cert_count >= JANUS_CADDY_TLS_MAX_CERTS) {
                return janus_caddy_fail(parser, token.line, token.column,
                                        "too many tls certificates");
            }
            entry = &tls_certs[tls_cert_count];
            if (janus_caddy_read_value(parser, &cert, true) != 1 ||
                janus_caddy_read_value(parser, &key, true) != 1 ||
                janus_caddy_copy_token(parser, &cert, entry->cert, sizeof(entry->cert),
                                       &entry->cert_len) != 0 ||
                janus_caddy_copy_token(parser, &key, entry->key, sizeof(entry->key),
                                       &entry->key_len) != 0) {
                return -1;
            }
            for (;;) {
                janus_caddy_token_t name;
                int read_result = janus_caddy_read_value(parser, &name, false);

                if (read_result < 0) {
                    return -1;
                }
                if (read_result == 0) {
                    break;
                }
                if (entry->name_count >= JANUS_CADDY_TLS_MAX_NAMES) {
                    return janus_caddy_fail(parser, name.line, name.column, "too many tls names");
                }
                if (janus_caddy_copy_token(parser, &name, entry->names[entry->name_count],
                                           JANUS_CADDY_TLS_NAME_CAP,
                                           &entry->name_lens[entry->name_count]) != 0) {
                    return -1;
                }
                entry->name_count++;
            }
            if (tls_cert_count > 0 && entry->name_count == 0) {
                return janus_caddy_fail(parser, token.line, token.column,
                                        "additional tls certificates require at least one name");
            }
            if (janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
            tls_cert_count++;
            has_tls = true;
        } else if (token.length == 15 && memcmp(token.text, "tls_client_auth", 15) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, tls_client_auth, sizeof(tls_client_auth),
                                       &tls_client_auth_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 13 && memcmp(token.text, "tls_client_ca", 13) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, tls_client_ca, sizeof(tls_client_ca),
                                       &tls_client_ca_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 14 && memcmp(token.text, "tls_client_crl", 14) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, tls_client_crl, sizeof(tls_client_crl),
                                       &tls_client_crl_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 16 && memcmp(token.text, "tls_verify_depth", 16) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, tls_verify_depth, sizeof(tls_verify_depth),
                                       &tls_verify_depth_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else {
            return janus_caddy_fail(parser, token.line, token.column, "unknown directive '%.*s'",
                                    (int)token.length, token.text);
        }
    }

    if (!has_tls) {
        if (tls_client_auth_len != 0 || tls_client_ca_len != 0 || tls_client_crl_len != 0 ||
            tls_verify_depth_len != 0) {
            return janus_caddy_fail(parser, token.line, token.column,
                                    "tls_client_* requires a tls certificate");
        }
        return janus_caddy_append(parser, "]}", sizeof("]}") - 1u);
    }

    if (janus_caddy_append(parser, "],\"tls\":{\"cert\":", sizeof("],\"tls\":{\"cert\":") - 1u) !=
            0 ||
        janus_caddy_append_string(parser, tls_certs[0].cert, tls_certs[0].cert_len) != 0 ||
        janus_caddy_append(parser, ",\"key\":", sizeof(",\"key\":") - 1u) != 0 ||
        janus_caddy_append_string(parser, tls_certs[0].key, tls_certs[0].key_len) != 0) {
        return -1;
    }
    if (tls_client_auth_len != 0 &&
        (janus_caddy_append(parser, ",\"client_auth\":", sizeof(",\"client_auth\":") - 1u) != 0 ||
         janus_caddy_append_string(parser, tls_client_auth, tls_client_auth_len) != 0)) {
        return -1;
    }
    if (tls_client_ca_len != 0 &&
        (janus_caddy_append(parser, ",\"client_ca\":", sizeof(",\"client_ca\":") - 1u) != 0 ||
         janus_caddy_append_string(parser, tls_client_ca, tls_client_ca_len) != 0)) {
        return -1;
    }
    if (tls_client_crl_len != 0 &&
        (janus_caddy_append(parser, ",\"client_crl\":", sizeof(",\"client_crl\":") - 1u) != 0 ||
         janus_caddy_append_string(parser, tls_client_crl, tls_client_crl_len) != 0)) {
        return -1;
    }
    if (tls_verify_depth_len != 0 &&
        (janus_caddy_append(parser, ",\"verify_depth\":", sizeof(",\"verify_depth\":") - 1u) != 0 ||
         janus_caddy_append(parser, tls_verify_depth, tls_verify_depth_len) != 0)) {
        return -1;
    }
    {
        bool any_named = false;
        bool first_cert = true;
        size_t cert_index;

        for (cert_index = 0; cert_index < tls_cert_count; cert_index++) {
            if (tls_certs[cert_index].name_count != 0) {
                any_named = true;
                break;
            }
        }
        if (any_named && janus_caddy_append(parser, ",\"certificates\":[",
                                            sizeof(",\"certificates\":[") - 1u) != 0) {
            return -1;
        }
        for (cert_index = 0; cert_index < tls_cert_count; cert_index++) {
            janus_caddy_tls_cert_t *entry = &tls_certs[cert_index];
            size_t name_index;

            if (entry->name_count == 0) {
                continue;
            }
            if (!first_cert && janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
                return -1;
            }
            first_cert = false;
            if (janus_caddy_append(parser, "{\"cert\":", sizeof("{\"cert\":") - 1u) != 0 ||
                janus_caddy_append_string(parser, entry->cert, entry->cert_len) != 0 ||
                janus_caddy_append(parser, ",\"key\":", sizeof(",\"key\":") - 1u) != 0 ||
                janus_caddy_append_string(parser, entry->key, entry->key_len) != 0 ||
                janus_caddy_append(parser, ",\"names\":[", sizeof(",\"names\":[") - 1u) != 0) {
                return -1;
            }
            for (name_index = 0; name_index < entry->name_count; name_index++) {
                if (name_index != 0 && janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
                    return -1;
                }
                if (janus_caddy_append_string(parser, entry->names[name_index],
                                              entry->name_lens[name_index]) != 0) {
                    return -1;
                }
            }
            if (janus_caddy_append(parser, "]}", sizeof("]}") - 1u) != 0) {
                return -1;
            }
        }
        if (any_named && janus_caddy_append(parser, "]", sizeof("]") - 1u) != 0) {
            return -1;
        }
    }
    return janus_caddy_append(parser, "}}", sizeof("}}") - 1u);
}

typedef enum janus_caddy_setting_type {
    JANUS_CADDY_SETTING_SIZE = 0,
    JANUS_CADDY_SETTING_U32,
    JANUS_CADDY_SETTING_BOOL,
} janus_caddy_setting_type_t;

typedef struct janus_caddy_setting {
    const char *name;
    janus_caddy_setting_type_t type;
    size_t offset;
    uint64_t min_value;
    uint64_t max_value;
} janus_caddy_setting_t;

static const janus_caddy_setting_t janus_caddy_limits_settings[] = {
    {"max_request_line", JANUS_CADDY_SETTING_SIZE,
     offsetof(janus_config_t, limits.max_request_line), 1, UINT64_MAX},
    {"max_uri_length", JANUS_CADDY_SETTING_SIZE, offsetof(janus_config_t, limits.max_uri_length), 1,
     UINT64_MAX},
    {"max_header_line", JANUS_CADDY_SETTING_SIZE, offsetof(janus_config_t, limits.max_header_line),
     1, UINT64_MAX},
    {"max_header_bytes", JANUS_CADDY_SETTING_SIZE,
     offsetof(janus_config_t, limits.max_header_bytes), 1, UINT64_MAX},
    {"max_header_count", JANUS_CADDY_SETTING_SIZE,
     offsetof(janus_config_t, limits.max_header_count), 1, UINT64_MAX},
    {"max_method_length", JANUS_CADDY_SETTING_SIZE,
     offsetof(janus_config_t, limits.max_method_length), 1, UINT64_MAX},
    {"max_host_length", JANUS_CADDY_SETTING_SIZE, offsetof(janus_config_t, limits.max_host_length),
     1, UINT64_MAX},
    {"max_body_bytes", JANUS_CADDY_SETTING_SIZE, offsetof(janus_config_t, limits.max_body_bytes), 1,
     UINT64_MAX},
    {"max_chunk_line", JANUS_CADDY_SETTING_SIZE, offsetof(janus_config_t, limits.max_chunk_line), 1,
     UINT64_MAX},
    {"max_trailer_bytes", JANUS_CADDY_SETTING_SIZE,
     offsetof(janus_config_t, limits.max_trailer_bytes), 1, UINT64_MAX},
    {"max_trailer_count", JANUS_CADDY_SETTING_SIZE,
     offsetof(janus_config_t, limits.max_trailer_count), 1, UINT64_MAX},
    {"h2_settings_timeout_ms", JANUS_CADDY_SETTING_U32,
     offsetof(janus_config_t, limits.h2_settings_timeout_ms), 0, 3600000},
    {"h2_idle_timeout_ms", JANUS_CADDY_SETTING_U32,
     offsetof(janus_config_t, limits.h2_idle_timeout_ms), 0, 3600000},
    {"allow_underscore_headers", JANUS_CADDY_SETTING_BOOL,
     offsetof(janus_config_t, limits.allow_underscore_headers), 0, 0},
    {"merge_slashes", JANUS_CADDY_SETTING_BOOL, offsetof(janus_config_t, limits.merge_slashes), 0,
     0},
};

static const janus_caddy_setting_t janus_caddy_timeout_settings[] = {
    {"client_idle_ms", JANUS_CADDY_SETTING_U32, offsetof(janus_config_t, timeouts.client_idle_ms),
     100, 3600000},
    {"upstream_connect_ms", JANUS_CADDY_SETTING_U32,
     offsetof(janus_config_t, timeouts.upstream_connect_ms), 100, 60000},
    {"upstream_io_ms", JANUS_CADDY_SETTING_U32, offsetof(janus_config_t, timeouts.upstream_io_ms),
     100, 600000},
    {"pool_idle_ms", JANUS_CADDY_SETTING_U32, offsetof(janus_config_t, timeouts.pool_idle_ms), 100,
     3600000},
    {"poll_interval_ms", JANUS_CADDY_SETTING_U32,
     offsetof(janus_config_t, timeouts.poll_interval_ms), 10, 5000},
};

static const janus_caddy_setting_t janus_caddy_proxy_settings[] = {
    {"backlog", JANUS_CADDY_SETTING_U32, offsetof(janus_config_t, proxy.backlog), 1, 65535},
    {"max_idle_per_upstream", JANUS_CADDY_SETTING_U32,
     offsetof(janus_config_t, proxy.max_idle_per_upstream), 0, 1024},
    {"max_idle_total", JANUS_CADDY_SETTING_U32, offsetof(janus_config_t, proxy.max_idle_total), 0,
     65536},
    {"max_upstream_header_bytes", JANUS_CADDY_SETTING_U32,
     offsetof(janus_config_t, proxy.max_upstream_header_bytes), 1024, 1048576},
};

static int janus_caddy_parse_setting_block(janus_caddy_parser_t *parser, const char *block_name,
                                           const janus_caddy_setting_t *settings,
                                           size_t setting_count, janus_config_t *config) {
    janus_caddy_token_t token;

    if (janus_caddy_expect(parser, JANUS_CADDY_TOKEN_LBRACE, &token) != 0) {
        return -1;
    }
    for (;;) {
        janus_caddy_token_t key;
        janus_caddy_token_t value;
        const janus_caddy_setting_t *setting = NULL;
        size_t index;

        if (janus_caddy_skip_newlines(parser) != 0) {
            return -1;
        }
        if (janus_caddy_peek(parser, &token) != 0) {
            return -1;
        }
        if (token.type == JANUS_CADDY_TOKEN_RBRACE) {
            return janus_caddy_next(parser, &token);
        }
        if (token.type != JANUS_CADDY_TOKEN_VALUE) {
            return janus_caddy_fail(parser, token.line, token.column, "expected %s option",
                                    block_name);
        }
        if (janus_caddy_next(parser, &key) != 0) {
            return -1;
        }
        for (index = 0; index < setting_count; index++) {
            if (strlen(settings[index].name) == key.length &&
                memcmp(settings[index].name, key.text, key.length) == 0) {
                setting = &settings[index];
                break;
            }
        }
        if (setting == NULL) {
            return janus_caddy_fail(parser, key.line, key.column, "unknown %s option '%.*s'",
                                    block_name, (int)key.length, key.text);
        }
        if (janus_caddy_read_value(parser, &value, true) != 1) {
            return -1;
        }
        if (setting->type == JANUS_CADDY_SETTING_BOOL) {
            bool parsed;

            if (value.length == 4 && memcmp(value.text, "true", 4) == 0) {
                parsed = true;
            } else if (value.length == 5 && memcmp(value.text, "false", 5) == 0) {
                parsed = false;
            } else {
                return janus_caddy_fail(parser, value.line, value.column,
                                        "%s must be true or false", setting->name);
            }
            *(bool *)((char *)config + setting->offset) = parsed;
        } else {
            uint64_t parsed = 0;
            size_t value_index;

            if (value.length == 0) {
                return janus_caddy_fail(parser, value.line, value.column, "%s requires a value",
                                        setting->name);
            }
            for (value_index = 0; value_index < value.length; value_index++) {
                unsigned char byte = (unsigned char)value.text[value_index];
                uint64_t digit;

                if (byte < '0' || byte > '9') {
                    return janus_caddy_fail(parser, value.line, value.column,
                                            "%s must be a non-negative integer", setting->name);
                }
                digit = (uint64_t)(byte - '0');
                if (parsed > (UINT64_MAX - digit) / 10u) {
                    return janus_caddy_fail(parser, value.line, value.column, "%s is too large",
                                            setting->name);
                }
                parsed = (parsed * 10u) + digit;
            }
            if (parsed < setting->min_value || parsed > setting->max_value) {
                return janus_caddy_fail(parser, value.line, value.column, "%s out of range",
                                        setting->name);
            }
            if (setting->type == JANUS_CADDY_SETTING_SIZE) {
                if (parsed > (uint64_t)SIZE_MAX) {
                    return janus_caddy_fail(parser, value.line, value.column, "%s is too large",
                                            setting->name);
                }
                *(size_t *)((char *)config + setting->offset) = (size_t)parsed;
            } else {
                *(uint32_t *)((char *)config + setting->offset) = (uint32_t)parsed;
            }
        }
        if (janus_caddy_consume_line_end(parser) != 0) {
            return -1;
        }
    }
}
typedef struct janus_caddy_process_options {
    char master[8];
    size_t master_len;
    char rlimit[16];
    size_t rlimit_len;
    char user[64];
    size_t user_len;
    char group[64];
    size_t group_len;
} janus_caddy_process_options_t;

static int janus_caddy_parse_global(janus_caddy_parser_t *parser, char *admin, size_t *admin_len,
                                    char *level, size_t *level_len, char *format,
                                    size_t *format_len, int *workers, bool *admin_set,
                                    janus_config_t *settings,
                                    janus_caddy_process_options_t *process) {
    janus_caddy_token_t token;

    if (janus_caddy_expect(parser, JANUS_CADDY_TOKEN_LBRACE, &token) != 0) {
        return -1;
    }

    for (;;) {
        if (janus_caddy_skip_newlines(parser) != 0) {
            return -1;
        }
        if (janus_caddy_peek(parser, &token) != 0) {
            return -1;
        }
        if (token.type == JANUS_CADDY_TOKEN_RBRACE) {
            return janus_caddy_next(parser, &token);
        }
        if (token.type == JANUS_CADDY_TOKEN_EOF) {
            return janus_caddy_fail(parser, token.line, token.column, "missing '}'");
        }
        if (token.type != JANUS_CADDY_TOKEN_VALUE) {
            return janus_caddy_fail(parser, token.line, token.column, "expected global option");
        }
        if (janus_caddy_next(parser, &token) != 0) {
            return -1;
        }

        if (token.length == 5 && memcmp(token.text, "admin", 5) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, admin, 256, admin_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
            *admin_set = true;
        } else if (token.length == 3 && memcmp(token.text, "log", 3) == 0) {
            janus_caddy_token_t next;

            if (janus_caddy_peek(parser, &next) != 0) {
                return -1;
            }
            if (next.type == JANUS_CADDY_TOKEN_LBRACE) {
                if (janus_caddy_next(parser, &next) != 0) {
                    return -1;
                }
                for (;;) {
                    janus_caddy_token_t key;
                    janus_caddy_token_t value;

                    if (janus_caddy_skip_newlines(parser) != 0) {
                        return -1;
                    }
                    if (janus_caddy_peek(parser, &next) != 0) {
                        return -1;
                    }
                    if (next.type == JANUS_CADDY_TOKEN_RBRACE) {
                        if (janus_caddy_next(parser, &next) != 0) {
                            return -1;
                        }
                        break;
                    }
                    if (next.type != JANUS_CADDY_TOKEN_VALUE) {
                        return janus_caddy_fail(parser, next.line, next.column,
                                                "expected log option");
                    }
                    if (janus_caddy_next(parser, &key) != 0) {
                        return -1;
                    }
                    if (janus_caddy_read_value(parser, &value, true) != 1) {
                        return -1;
                    }
                    if (key.length == 5 && memcmp(key.text, "level", 5) == 0) {
                        if (janus_caddy_copy_token(parser, &value, level, 32, level_len) != 0) {
                            return -1;
                        }
                    } else if (key.length == 6 && memcmp(key.text, "format", 6) == 0) {
                        if (janus_caddy_copy_token(parser, &value, format, 16, format_len) != 0) {
                            return -1;
                        }
                    } else {
                        return janus_caddy_fail(parser, key.line, key.column,
                                                "unknown log option '%.*s'", (int)key.length,
                                                key.text);
                    }
                    if (janus_caddy_consume_line_end(parser) != 0) {
                        return -1;
                    }
                }
                if (janus_caddy_consume_line_end(parser) != 0) {
                    return -1;
                }
            } else {
                if (janus_caddy_read_value(parser, &next, true) != 1 ||
                    janus_caddy_copy_token(parser, &next, level, 32, level_len) != 0 ||
                    janus_caddy_consume_line_end(parser) != 0) {
                    return -1;
                }
            }
        } else if (token.length == 14 && memcmp(token.text, "master_process", 14) == 0) {
            janus_caddy_token_t value;
            char text[16];
            size_t text_len = 0;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, text, sizeof(text), &text_len) != 0) {
                return -1;
            }
            if ((text_len == 2 && memcmp(text, "on", 2) == 0) ||
                (text_len == 4 && memcmp(text, "true", 4) == 0) ||
                (text_len == 1 && text[0] == '1')) {
                memcpy(process->master, "true", 5);
                process->master_len = 4;
            } else if ((text_len == 3 && memcmp(text, "off", 3) == 0) ||
                       (text_len == 5 && memcmp(text, "false", 5) == 0) ||
                       (text_len == 1 && text[0] == '0')) {
                memcpy(process->master, "false", 6);
                process->master_len = 5;
            } else {
                return janus_caddy_fail(parser, value.line, value.column,
                                        "invalid master_process value");
            }
            if (janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 13 && memcmp(token.text, "rlimit_nofile", 13) == 0) {
            janus_caddy_token_t value;
            size_t index;

            if (janus_caddy_read_value(parser, &value, true) != 1 || value.length == 0 ||
                value.length >= sizeof(process->rlimit)) {
                return -1;
            }
            for (index = 0; index < value.length; index++) {
                unsigned char byte = (unsigned char)value.text[index];

                if (byte < '0' || byte > '9') {
                    return janus_caddy_fail(parser, value.line, value.column,
                                            "invalid rlimit_nofile value");
                }
            }
            memcpy(process->rlimit, value.text, value.length);
            process->rlimit[value.length] = '\0';
            process->rlimit_len = value.length;
            if (janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 4 && memcmp(token.text, "user", 4) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, process->user, sizeof(process->user),
                                       &process->user_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 5 && memcmp(token.text, "group", 5) == 0) {
            janus_caddy_token_t value;

            if (janus_caddy_read_value(parser, &value, true) != 1 ||
                janus_caddy_copy_token(parser, &value, process->group, sizeof(process->group),
                                       &process->group_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 7 && memcmp(token.text, "workers", 7) == 0) {
            janus_caddy_token_t value;
            size_t index;
            int parsed = 0;

            if (janus_caddy_read_value(parser, &value, true) != 1 || value.length == 0) {
                return -1;
            }
            for (index = 0; index < value.length; index++) {
                unsigned char byte = (unsigned char)value.text[index];

                if (byte < '0' || byte > '9') {
                    return janus_caddy_fail(parser, value.line, value.column,
                                            "invalid workers value");
                }
                parsed = (parsed * 10) + (int)(byte - '0');
                if (parsed > JANUS_MAX_WORKERS) {
                    return janus_caddy_fail(parser, value.line, value.column,
                                            "workers out of range");
                }
            }
            *workers = parsed;
            if (janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else if (token.length == 6 && memcmp(token.text, "limits", 6) == 0) {
            if (janus_caddy_parse_setting_block(parser, "limits", janus_caddy_limits_settings,
                                                sizeof(janus_caddy_limits_settings) /
                                                    sizeof(janus_caddy_limits_settings[0]),
                                                settings) != 0) {
                return -1;
            }
        } else if (token.length == 8 && memcmp(token.text, "timeouts", 8) == 0) {
            if (janus_caddy_parse_setting_block(parser, "timeouts", janus_caddy_timeout_settings,
                                                sizeof(janus_caddy_timeout_settings) /
                                                    sizeof(janus_caddy_timeout_settings[0]),
                                                settings) != 0) {
                return -1;
            }
        } else if (token.length == 5 && memcmp(token.text, "proxy", 5) == 0) {
            if (janus_caddy_parse_setting_block(parser, "proxy", janus_caddy_proxy_settings,
                                                sizeof(janus_caddy_proxy_settings) /
                                                    sizeof(janus_caddy_proxy_settings[0]),
                                                settings) != 0) {
                return -1;
            }
        } else {
            return janus_caddy_fail(parser, token.line, token.column,
                                    "unknown global option '%.*s'", (int)token.length, token.text);
        }
    }
}

static int janus_caddy_append_size(janus_caddy_parser_t *parser, const char *key, size_t value,
                                   bool first) {
    if ((!first && janus_caddy_append(parser, ",", 1) != 0) ||
        janus_caddy_appendf(parser, "\"%s\":%zu", key, value) != 0) {
        return -1;
    }
    return 0;
}

static int janus_caddy_append_u32(janus_caddy_parser_t *parser, const char *key, uint32_t value,
                                  bool first) {
    if ((!first && janus_caddy_append(parser, ",", 1) != 0) ||
        janus_caddy_appendf(parser, "\"%s\":%u", key, value) != 0) {
        return -1;
    }
    return 0;
}

static int janus_caddy_append_bool(janus_caddy_parser_t *parser, const char *key, bool value,
                                   bool first) {
    const char *text = value ? "true" : "false";

    if ((!first && janus_caddy_append(parser, ",", 1) != 0) ||
        janus_caddy_appendf(parser, "\"%s\":", key) != 0 ||
        janus_caddy_append(parser, text, value ? 4u : 5u) != 0) {
        return -1;
    }
    return 0;
}

static int janus_caddy_write_runtime_settings(janus_caddy_parser_t *parser,
                                              const janus_config_t *settings) {
    if (janus_caddy_append(parser, "\"limits\":{", sizeof("\"limits\":{") - 1u) != 0 ||
        janus_caddy_append_size(parser, "max_request_line", settings->limits.max_request_line,
                                true) != 0 ||
        janus_caddy_append_size(parser, "max_uri_length", settings->limits.max_uri_length, false) !=
            0 ||
        janus_caddy_append_size(parser, "max_header_line", settings->limits.max_header_line,
                                false) != 0 ||
        janus_caddy_append_size(parser, "max_header_bytes", settings->limits.max_header_bytes,
                                false) != 0 ||
        janus_caddy_append_size(parser, "max_header_count", settings->limits.max_header_count,
                                false) != 0 ||
        janus_caddy_append_size(parser, "max_method_length", settings->limits.max_method_length,
                                false) != 0 ||
        janus_caddy_append_size(parser, "max_host_length", settings->limits.max_host_length,
                                false) != 0 ||
        janus_caddy_append_size(parser, "max_body_bytes", settings->limits.max_body_bytes, false) !=
            0 ||
        janus_caddy_append_size(parser, "max_chunk_line", settings->limits.max_chunk_line, false) !=
            0 ||
        janus_caddy_append_size(parser, "max_trailer_bytes", settings->limits.max_trailer_bytes,
                                false) != 0 ||
        janus_caddy_append_size(parser, "max_trailer_count", settings->limits.max_trailer_count,
                                false) != 0 ||
        janus_caddy_append_u32(parser, "h2_settings_timeout_ms",
                               settings->limits.h2_settings_timeout_ms, false) != 0 ||
        janus_caddy_append_u32(parser, "h2_idle_timeout_ms", settings->limits.h2_idle_timeout_ms,
                               false) != 0 ||
        janus_caddy_append_bool(parser, "allow_underscore_headers",
                                settings->limits.allow_underscore_headers, false) != 0 ||
        janus_caddy_append_bool(parser, "merge_slashes", settings->limits.merge_slashes, false) !=
            0 ||
        janus_caddy_append(parser, "},\"timeouts\":{", sizeof("},\"timeouts\":{") - 1u) != 0 ||
        janus_caddy_append_u32(parser, "client_idle_ms", settings->timeouts.client_idle_ms, true) !=
            0 ||
        janus_caddy_append_u32(parser, "upstream_connect_ms",
                               settings->timeouts.upstream_connect_ms, false) != 0 ||
        janus_caddy_append_u32(parser, "upstream_io_ms", settings->timeouts.upstream_io_ms,
                               false) != 0 ||
        janus_caddy_append_u32(parser, "pool_idle_ms", settings->timeouts.pool_idle_ms, false) !=
            0 ||
        janus_caddy_append_u32(parser, "poll_interval_ms", settings->timeouts.poll_interval_ms,
                               false) != 0 ||
        janus_caddy_append(parser, "},\"proxy\":{", sizeof("},\"proxy\":{") - 1u) != 0 ||
        janus_caddy_append_u32(parser, "backlog", settings->proxy.backlog, true) != 0 ||
        janus_caddy_append_u32(parser, "max_idle_per_upstream",
                               settings->proxy.max_idle_per_upstream, false) != 0 ||
        janus_caddy_append_u32(parser, "max_idle_total", settings->proxy.max_idle_total, false) !=
            0 ||
        janus_caddy_append_u32(parser, "max_upstream_header_bytes",
                               settings->proxy.max_upstream_header_bytes, false) != 0 ||
        janus_caddy_append(parser, "},", sizeof("},") - 1u) != 0) {
        return -1;
    }
    return 0;
}
int janus_caddyfile_to_json(const char *text, size_t length, const janus_json_limits_t *limits,
                            janus_buffer_t *output, janus_error_t *error) {
    janus_caddy_parser_t parser;
    janus_caddy_token_t token;
    char admin[256] = JANUS_DEFAULT_ADMIN_LISTEN;
    size_t admin_len = sizeof(JANUS_DEFAULT_ADMIN_LISTEN) - 1u;
    char level[32] = "info";
    size_t level_len = sizeof("info") - 1u;
    char format[16] = "text";
    size_t format_len = sizeof("text") - 1u;
    int workers = 0;
    bool admin_set = false;
    janus_config_t settings;
    janus_caddy_process_options_t process;
    bool first_server = true;

    memset(&process, 0, sizeof(process));
    memcpy(process.master, "false", 6);
    process.master_len = 5;
    memcpy(process.rlimit, "0", 2);
    process.rlimit_len = 1;
    janus_config_init(&settings, NULL);
    (void)limits;

    if (text == NULL || output == NULL) {
        if (error != NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid Caddyfile adapter arguments");
        }
        return -EINVAL;
    }

    memset(&parser, 0, sizeof(parser));
    parser.data = text;
    parser.length = length;
    parser.line = 1;
    parser.column = 1;
    parser.output = output;
    parser.error = error;

    if (janus_caddy_skip_newlines(&parser) != 0) {
        return -1;
    }
    if (janus_caddy_peek(&parser, &token) != 0) {
        return -1;
    }
    if (token.type == JANUS_CADDY_TOKEN_LBRACE) {
        if (janus_caddy_parse_global(&parser, admin, &admin_len, level, &level_len, format,
                                     &format_len, &workers, &admin_set, &settings, &process) != 0) {
            return -1;
        }
    }

    if (janus_caddy_appendf(&parser, "{\"workers\":%d", workers) != 0 ||
        janus_caddy_appendf(&parser, ",\"master_process\":%.*s,\"rlimit_nofile\":%.*s",
                            (int)process.master_len, process.master, (int)process.rlimit_len,
                            process.rlimit) != 0) {
        return -1;
    }
    if (process.user_len != 0 &&
        (janus_caddy_append(&parser, ",\"user\":", sizeof(",\"user\":") - 1u) != 0 ||
         janus_caddy_append_string(&parser, process.user, process.user_len) != 0)) {
        return -1;
    }
    if (process.group_len != 0 &&
        (janus_caddy_append(&parser, ",\"group\":", sizeof(",\"group\":") - 1u) != 0 ||
         janus_caddy_append_string(&parser, process.group, process.group_len) != 0)) {
        return -1;
    }
    if (admin_set && (janus_caddy_append(&parser, ",\"admin\":{\"listen\":",
                                         sizeof(",\"admin\":{\"listen\":") - 1u) != 0 ||
                      janus_caddy_append_string(&parser, admin, admin_len) != 0 ||
                      janus_caddy_append(&parser, "}", sizeof("}") - 1u) != 0)) {
        return -1;
    }
    if (janus_caddy_append(
            &parser, ",\"logging\":{\"level\":", sizeof(",\"logging\":{\"level\":") - 1u) != 0 ||
        janus_caddy_append_string(&parser, level, level_len) != 0 ||
        janus_caddy_append(&parser, ",\"format\":", sizeof(",\"format\":") - 1u) != 0 ||
        janus_caddy_append_string(&parser, format, format_len) != 0 ||
        janus_caddy_append(&parser, "},", sizeof("},") - 1u) != 0 ||
        janus_caddy_write_runtime_settings(&parser, &settings) != 0 ||
        janus_caddy_append(&parser, "\"apps\":{\"http\":{\"servers\":[",
                           sizeof("\"apps\":{\"http\":{\"servers\":[") - 1u) != 0) {
        return -1;
    }

    for (;;) {
        char listen[320];
        size_t listen_len;
        char host[256] = {0};
        size_t host_len = 0;
        char path[512];
        size_t path_len = 0;
        const char *label;
        size_t label_len;
        size_t authority_len;
        const char *default_port = "80";
        bool has_port = false;
        size_t index;

        if (janus_caddy_skip_newlines(&parser) != 0) {
            return -1;
        }
        if (janus_caddy_peek(&parser, &token) != 0) {
            return -1;
        }
        if (token.type == JANUS_CADDY_TOKEN_EOF) {
            break;
        }
        if (token.type != JANUS_CADDY_TOKEN_VALUE) {
            return janus_caddy_fail(&parser, token.line, token.column, "expected site address");
        }
        if (janus_caddy_next(&parser, &token) != 0) {
            return -1;
        }

        label = token.text;
        label_len = token.length;
        if (label_len >= 7 && memcmp(label, "http://", 7) == 0) {
            label += 7;
            label_len -= 7;
        } else if (label_len >= 8 && memcmp(label, "https://", 8) == 0) {
            label += 8;
            label_len -= 8;
            default_port = "443";
        }

        authority_len = label_len;
        for (index = 0; index < label_len; index++) {
            if (label[index] == '/') {
                authority_len = index;
                break;
            }
        }
        if (authority_len == 0) {
            return janus_caddy_fail(&parser, token.line, token.column, "missing site host");
        }

        if (authority_len < label_len) {
            path_len = label_len - authority_len;
            if (path_len + 1u > sizeof(path) || label[authority_len] != '/') {
                return janus_caddy_fail(&parser, token.line, token.column, "invalid site path");
            }
            memcpy(path, label + authority_len, path_len);
            path[path_len] = '\0';
        }

        if (label[0] == '[') {
            const char *closing = (const char *)memchr(label, ']', authority_len);

            if (closing == NULL) {
                return janus_caddy_fail(&parser, token.line, token.column,
                                        "invalid IPv6 site address");
            }
            host_len = (size_t)(closing - label) + 1u;
            if (host_len < authority_len) {
                if (label[host_len] != ':') {
                    return janus_caddy_fail(&parser, token.line, token.column,
                                            "invalid site address");
                }
                has_port = true;
            }
        } else {
            const char *colon = (const char *)memchr(label, ':', authority_len);

            if (colon != NULL) {
                host_len = (size_t)(colon - label);
                has_port = true;
            } else {
                host_len = authority_len;
            }
        }

        if (host_len + 1u > sizeof(host)) {
            return janus_caddy_fail(&parser, token.line, token.column, "site host too long");
        }
        if (host_len > 0) {
            memcpy(host, label, host_len);
            host[host_len] = '\0';
        }

        if (has_port) {
            if (authority_len + 1u > sizeof(listen)) {
                return janus_caddy_fail(&parser, token.line, token.column, "site address too long");
            }
            memcpy(listen, label, authority_len);
            listen[authority_len] = '\0';
            listen_len = authority_len;
        } else {
            size_t port_len = strlen(default_port);
            size_t total = authority_len + 1u + port_len;

            if (total + 1u > sizeof(listen)) {
                return janus_caddy_fail(&parser, token.line, token.column, "site address too long");
            }
            memcpy(listen, label, authority_len);
            listen[authority_len] = ':';
            memcpy(listen + authority_len + 1u, default_port, port_len);
            listen[total] = '\0';
            listen_len = total;
        }

        if (janus_caddy_parse_site(&parser, listen, listen_len, host_len > 0 ? host : NULL,
                                   host_len, path_len > 0 ? path : NULL, path_len,
                                   &first_server) != 0) {
            return -1;
        }
    }

    return janus_caddy_append(&parser, "]}}}", sizeof("]}}}") - 1u);
}
