#include "janus/config/caddyfile.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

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
    char health_uri[2048] = "";
    char health_interval_ms[16] = "10000";
    char health_timeout_ms[16] = "2000";
    size_t retries_len = 1;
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
        if (!first_upstream && janus_caddy_append(parser, ",", sizeof(",") - 1u) != 0) {
            return -1;
        }
        first_upstream = false;
        if (janus_caddy_append(parser, "{\"address\":", sizeof("{\"address\":") - 1u) != 0 ||
            janus_caddy_append_string(parser, upstream.text, upstream.length) != 0 ||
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
        janus_caddy_append(parser, retries, retries_len) != 0) {
        return -1;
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

static int janus_caddy_parse_site(janus_caddy_parser_t *parser, const char *listen,
                                  size_t listen_len, const char *host, size_t host_len,
                                  const char *path, size_t path_len, bool *first_server) {
    janus_caddy_token_t token;
    char tls_cert[4096] = "";
    char tls_key[4096] = "";
    size_t tls_cert_len = 0;
    size_t tls_key_len = 0;
    bool first_route = true;
    bool has_tls = false;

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

            if (janus_caddy_read_value(parser, &cert, true) != 1 ||
                janus_caddy_read_value(parser, &key, true) != 1 ||
                janus_caddy_copy_token(parser, &cert, tls_cert, sizeof(tls_cert), &tls_cert_len) !=
                    0 ||
                janus_caddy_copy_token(parser, &key, tls_key, sizeof(tls_key), &tls_key_len) != 0 ||
                janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
            has_tls = true;
        } else {
            return janus_caddy_fail(parser, token.line, token.column, "unknown directive '%.*s'",
                                    (int)token.length, token.text);
        }
    }

    if (has_tls) {
        if (janus_caddy_append(parser,
                               "],\"tls\":{\"cert\":", sizeof("],\"tls\":{\"cert\":") - 1u) != 0 ||
            janus_caddy_append_string(parser, tls_cert, tls_cert_len) != 0 ||
            janus_caddy_append(parser, ",\"key\":", sizeof(",\"key\":") - 1u) != 0 ||
            janus_caddy_append_string(parser, tls_key, tls_key_len) != 0 ||
            janus_caddy_append(parser, "}}", sizeof("}}") - 1u) != 0) {
            return -1;
        }
        return 0;
    }

    return janus_caddy_append(parser, "]}", sizeof("]}") - 1u);
}

static int janus_caddy_parse_global(janus_caddy_parser_t *parser, char *admin, size_t *admin_len,
                                    char *level, size_t *level_len, char *format,
                                    size_t *format_len, int *workers) {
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
                if (parsed > 1024) {
                    return janus_caddy_fail(parser, value.line, value.column,
                                            "workers out of range");
                }
            }
            *workers = parsed;
            if (janus_caddy_consume_line_end(parser) != 0) {
                return -1;
            }
        } else {
            return janus_caddy_fail(parser, token.line, token.column,
                                    "unknown global option '%.*s'", (int)token.length, token.text);
        }
    }
}

int janus_caddyfile_to_json(const char *text, size_t length, const janus_json_limits_t *limits,
                            janus_buffer_t *output, janus_error_t *error) {
    janus_caddy_parser_t parser;
    janus_caddy_token_t token;
    char admin[256] = "127.0.0.1:2019";
    size_t admin_len = sizeof("127.0.0.1:2019") - 1u;
    char level[32] = "info";
    size_t level_len = sizeof("info") - 1u;
    char format[16] = "text";
    size_t format_len = sizeof("text") - 1u;
    int workers = 0;
    bool first_server = true;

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
                                     &format_len, &workers) != 0) {
            return -1;
        }
    }

    if (janus_caddy_appendf(&parser, "{\"workers\":%d,\"admin\":{\"listen\":", workers) != 0 ||
        janus_caddy_append_string(&parser, admin, admin_len) != 0 ||
        janus_caddy_append(
            &parser, "},\"logging\":{\"level\":", sizeof("},\"logging\":{\"level\":") - 1u) != 0 ||
        janus_caddy_append_string(&parser, level, level_len) != 0 ||
        janus_caddy_append(&parser, ",\"format\":", sizeof(",\"format\":") - 1u) != 0 ||
        janus_caddy_append_string(&parser, format, format_len) != 0 ||
        janus_caddy_append(&parser, "},\"apps\":{\"http\":{\"servers\":[",
                           sizeof("},\"apps\":{\"http\":{\"servers\":[") - 1u) != 0) {
        return -1;
    }

    for (;;) {
        char listen[320];
        size_t listen_len;
        char host[256];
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
