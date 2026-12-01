#include "janus/http/parser.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "janus/http/uri.h"

enum {
    JANUS_HTTP_PARSER_LINE_HARD_CAP = 64 * 1024,
};

static int janus_http_parser_fail(janus_http_parser_t *parser, int status, const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

static int janus_http_parser_fail(janus_http_parser_t *parser, int status, const char *format,
                                  ...) {
    va_list args;

    parser->state = JANUS_HTTP_PARSER_ERROR;
    parser->error_status = status;
    parser->error.code = -status;
    parser->error.file = __FILE__;
    parser->error.line = __LINE__;
    parser->error.message[0] = '\0';

    if (format != NULL) {
        va_start(args, format);
        (void)vsnprintf(parser->error.message, sizeof(parser->error.message), format, args);
        va_end(args);
    }
    return -1;
}

static size_t janus_http_parser_effective_limit(size_t limit) {
    if (limit == JANUS_HTTP_LIMIT_UNLIMITED || limit > JANUS_HTTP_PARSER_LINE_HARD_CAP) {
        return JANUS_HTTP_PARSER_LINE_HARD_CAP;
    }
    return limit;
}

static size_t janus_http_parser_line_limit(const janus_http_parser_t *parser) {
    if (parser->state == JANUS_HTTP_PARSER_REQUEST_LINE) {
        return janus_http_parser_effective_limit(parser->limits.max_request_line);
    }
    return janus_http_parser_effective_limit(parser->limits.max_header_line);
}

static int janus_http_parser_account_header_byte(janus_http_parser_t *parser) {
    if (parser->total_header_bytes == SIZE_MAX) {
        return janus_http_parser_fail(parser, 431, "header block size overflow");
    }

    parser->total_header_bytes++;
    if (parser->limits.max_header_bytes != JANUS_HTTP_LIMIT_UNLIMITED &&
        parser->total_header_bytes > parser->limits.max_header_bytes) {
        return janus_http_parser_fail(parser, 431, "header block exceeds limit");
    }
    return 0;
}

static bool janus_http_parser_ascii_equal_ci(const char *left, size_t left_len, const char *right,
                                             size_t right_len) {
    size_t index;

    if (left_len != right_len) {
        return false;
    }
    for (index = 0; index < left_len; index++) {
        unsigned char a = (unsigned char)left[index];
        unsigned char b = (unsigned char)right[index];

        if (a >= 'A' && a <= 'Z') {
            a = (unsigned char)(a + ('a' - 'A'));
        }
        if (b >= 'A' && b <= 'Z') {
            b = (unsigned char)(b + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static bool janus_http_parser_parse_u64(const char *text, size_t length, uint64_t *out) {
    uint64_t value = 0;
    size_t index;

    if (text == NULL || length == 0) {
        return false;
    }

    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        uint64_t digit;

        if (byte < '0' || byte > '9') {
            return false;
        }
        digit = (uint64_t)(byte - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = (value * 10u) + digit;
    }

    *out = value;
    return true;
}

static int janus_http_parser_parse_request_line(janus_http_parser_t *parser, const char *line,
                                                size_t line_len) {
    const char *first_space;
    const char *second_space;
    const char *version;
    size_t method_len;
    size_t target_len;
    size_t version_len;
    janus_http_uri_t uri;
    char *method_copy;
    int result;

    if (line_len == 0) {
        return janus_http_parser_fail(parser, 400, "empty request line");
    }

    first_space = (const char *)memchr(line, ' ', line_len);
    if (first_space == NULL) {
        return janus_http_parser_fail(parser, 400, "malformed request line");
    }
    method_len = (size_t)(first_space - line);
    if (method_len == 0) {
        return janus_http_parser_fail(parser, 400, "empty method");
    }
    if (parser->limits.max_method_length != JANUS_HTTP_LIMIT_UNLIMITED &&
        method_len > parser->limits.max_method_length) {
        return janus_http_parser_fail(parser, 400, "method too long");
    }
    if (!janus_http_header_name_valid(line, method_len, true)) {
        return janus_http_parser_fail(parser, 400, "invalid method token");
    }

    {
        const char *rest = first_space + 1;
        size_t rest_len = line_len - method_len - 1u;

        second_space = (const char *)memchr(rest, ' ', rest_len);
        if (second_space == NULL) {
            return janus_http_parser_fail(parser, 400, "malformed request line");
        }
        target_len = (size_t)(second_space - rest);
        if (target_len == 0) {
            return janus_http_parser_fail(parser, 400, "empty request target");
        }

        version = second_space + 1;
        version_len = rest_len - target_len - 1u;
        if (memchr(version, ' ', version_len) != NULL ||
            memchr(version, '\t', version_len) != NULL) {
            return janus_http_parser_fail(parser, 400, "malformed HTTP version");
        }
        if (version_len != 8u) {
            if (version_len >= 5u && memcmp(version, "HTTP/", 5) == 0) {
                return janus_http_parser_fail(parser, 505, "unsupported HTTP version");
            }
            return janus_http_parser_fail(parser, 400, "malformed HTTP version");
        }
        if (memcmp(version, "HTTP/1.1", 8) == 0) {
            parser->request.version = JANUS_HTTP_VERSION_11;
        } else if (memcmp(version, "HTTP/1.0", 8) == 0) {
            parser->request.version = JANUS_HTTP_VERSION_10;
        } else if (memcmp(version, "HTTP/", 5) == 0) {
            return janus_http_parser_fail(parser, 505, "unsupported HTTP version");
        } else {
            return janus_http_parser_fail(parser, 400, "malformed HTTP version");
        }

        method_copy = (char *)janus_pool_alloc(parser->pool, method_len + 1u);
        if (method_copy == NULL) {
            return janus_http_parser_fail(parser, 500, "out of memory copying method");
        }
        memcpy(method_copy, line, method_len);
        method_copy[method_len] = '\0';

        parser->request.method = janus_http_method_parse(line, method_len);
        parser->request.method_name = method_copy;
        parser->request.method_len = method_len;

        result = janus_http_uri_parse(&uri, rest, target_len, parser->request.method,
                                      &parser->limits, parser->pool, &parser->error);
        if (result != 0) {
            parser->state = JANUS_HTTP_PARSER_ERROR;
            parser->error_status = result == -E2BIG ? 414 : (result == -ENOMEM ? 500 : 400);
            return -1;
        }

        parser->request.target_form = uri.form;
        parser->request.target = uri.raw;
        parser->request.target_len = uri.raw_len;
        parser->request.scheme = uri.scheme;
        parser->request.scheme_len = uri.scheme_len;
        parser->request.host = uri.host;
        parser->request.host_len = uri.host_len;
        parser->request.port = uri.port;
        parser->request.has_port = uri.has_port;
        parser->request.path = uri.path;
        parser->request.path_len = uri.path_len;
        parser->request.query = uri.query;
        parser->request.query_len = uri.query_len;
    }

    return 0;
}

static int janus_http_parser_parse_header_line(janus_http_parser_t *parser, const char *line,
                                               size_t line_len) {
    const char *colon;
    const char *value;
    size_t name_len;
    size_t value_len;
    int result;

    if (line_len == 0) {
        return janus_http_parser_fail(parser, 400, "empty header line");
    }
    if (line[0] == ' ' || line[0] == '\t') {
        return janus_http_parser_fail(parser, 400, "obsolete line folding is not allowed");
    }

    colon = (const char *)memchr(line, ':', line_len);
    if (colon == NULL) {
        return janus_http_parser_fail(parser, 400, "header line without colon");
    }
    name_len = (size_t)(colon - line);
    if (name_len == 0) {
        return janus_http_parser_fail(parser, 400, "empty header name");
    }
    if (colon > line && (colon[-1] == ' ' || colon[-1] == '\t')) {
        return janus_http_parser_fail(parser, 400, "whitespace before colon");
    }
    if (!janus_http_header_name_valid(line, name_len, parser->limits.allow_underscore_headers)) {
        return janus_http_parser_fail(parser, 400, "invalid header name");
    }

    value = colon + 1;
    value_len = line_len - name_len - 1u;
    while (value_len > 0 && (*value == ' ' || *value == '\t')) {
        value++;
        value_len--;
    }
    while (value_len > 0 && (value[value_len - 1u] == ' ' || value[value_len - 1u] == '\t')) {
        value_len--;
    }
    if (!janus_http_header_value_valid(value, value_len)) {
        return janus_http_parser_fail(parser, 400, "invalid header value");
    }

    if (janus_http_header_name_equals(line, name_len, "host")) {
        if (parser->has_host_header) {
            return janus_http_parser_fail(parser, 400, "duplicate Host header");
        }
        parser->has_host_header = true;
        result = janus_http_validate_host(
            value, value_len, &parser->limits, parser->pool, &parser->request.host_header,
            &parser->request.host_header_len, &parser->request.host_header_port,
            &parser->request.host_header_has_port, &parser->error);
        if (result != 0) {
            parser->state = JANUS_HTTP_PARSER_ERROR;
            parser->error_status = result == -E2BIG ? 400 : (result == -ENOMEM ? 500 : 400);
            return -1;
        }
    } else if (janus_http_header_name_equals(line, name_len, "content-length")) {
        uint64_t content_length;

        if (parser->has_content_length) {
            return janus_http_parser_fail(parser, 400, "duplicate Content-Length header");
        }
        parser->has_content_length = true;
        if (!janus_http_parser_parse_u64(value, value_len, &content_length)) {
            return janus_http_parser_fail(parser, 400, "invalid Content-Length");
        }
        if (parser->limits.max_body_bytes != JANUS_HTTP_LIMIT_UNLIMITED &&
            content_length > parser->limits.max_body_bytes) {
            return janus_http_parser_fail(parser, 413, "request body exceeds limit");
        }
        parser->request.content_length = content_length;
    } else if (janus_http_header_name_equals(line, name_len, "transfer-encoding")) {
        if (parser->has_transfer_encoding) {
            return janus_http_parser_fail(parser, 400, "duplicate Transfer-Encoding header");
        }
        parser->has_transfer_encoding = true;
        if (parser->request.version == JANUS_HTTP_VERSION_10) {
            return janus_http_parser_fail(parser, 400, "Transfer-Encoding requires HTTP/1.1");
        }
        if (!janus_http_parser_ascii_equal_ci(value, value_len, "chunked", 7)) {
            return janus_http_parser_fail(parser, 501, "unsupported Transfer-Encoding");
        }
    } else if (janus_http_header_name_equals(line, name_len, "connection")) {
        if (!janus_http_token_list_valid(value, value_len)) {
            return janus_http_parser_fail(parser, 400, "invalid Connection header");
        }
        if (janus_http_token_list_contains(value, value_len, "close")) {
            parser->connection_close = true;
        }
        if (janus_http_token_list_contains(value, value_len, "keep-alive")) {
            parser->connection_keep_alive = true;
        }
        if (janus_http_token_list_contains(value, value_len, "upgrade")) {
            parser->connection_upgrade = true;
        }
    } else if (janus_http_header_name_equals(line, name_len, "expect")) {
        if (!janus_http_token_list_valid(value, value_len)) {
            return janus_http_parser_fail(parser, 400, "invalid Expect header");
        }
        if (janus_http_token_list_contains(value, value_len, "100-continue")) {
            parser->request.expect_continue = true;
        }
    } else if (janus_http_header_name_equals(line, name_len, "upgrade")) {
        if (!janus_http_token_list_valid(value, value_len)) {
            return janus_http_parser_fail(parser, 400, "invalid Upgrade header");
        }
        parser->has_upgrade_value = true;
    } else if (janus_http_header_name_equals(line, name_len, "te") ||
               janus_http_header_name_equals(line, name_len, "trailer")) {
        if (!janus_http_token_list_valid(value, value_len)) {
            return janus_http_parser_fail(parser, 400, "invalid token list header");
        }
    }

    result = janus_http_headers_add(&parser->request.headers, line, name_len, value, value_len);
    if (result != 0) {
        if (result == -ENOMEM) {
            return janus_http_parser_fail(parser, 500, "out of memory adding header");
        }
        if (result == -EOVERFLOW) {
            return janus_http_parser_fail(parser, 431, "header size overflow");
        }
        return janus_http_parser_fail(parser, 400, "invalid header");
    }

    if (janus_http_header_name_equals(line, name_len, "upgrade")) {
        const janus_http_header_t *entry =
            janus_http_headers_get(&parser->request.headers, line, name_len);

        if (entry != NULL) {
            parser->request.upgrade = entry->value;
            parser->request.upgrade_len = entry->value_len;
        }
    }

    return 0;
}

static int janus_http_parser_finalize_headers(janus_http_parser_t *parser) {
    janus_http_request_t *request = &parser->request;

    if (parser->has_content_length && parser->has_transfer_encoding) {
        return janus_http_parser_fail(
            parser, 400, "Content-Length and Transfer-Encoding are mutually exclusive");
    }

    if (parser->has_transfer_encoding) {
        request->body_mode = JANUS_HTTP_BODY_CHUNKED;
        request->content_length = 0;
    } else if (parser->has_content_length) {
        request->body_mode = JANUS_HTTP_BODY_CONTENT_LENGTH;
    } else {
        request->body_mode = JANUS_HTTP_BODY_NONE;
        request->content_length = 0;
    }

    if (request->method == JANUS_HTTP_METHOD_CONNECT) {
        if (request->version == JANUS_HTTP_VERSION_10) {
            return janus_http_parser_fail(parser, 400, "CONNECT requires HTTP/1.1");
        }
        if (parser->has_transfer_encoding || request->content_length > 0) {
            return janus_http_parser_fail(parser, 400, "CONNECT requests must not carry a body");
        }
        request->body_mode = JANUS_HTTP_BODY_NONE;
        request->content_length = 0;
    }

    if (request->target_form == JANUS_HTTP_TARGET_FORM_ORIGIN ||
        request->target_form == JANUS_HTTP_TARGET_FORM_ASTERISK) {
        if (request->version == JANUS_HTTP_VERSION_11 && !parser->has_host_header) {
            return janus_http_parser_fail(parser, 400, "missing Host header");
        }
        if (parser->has_host_header) {
            request->host = request->host_header;
            request->host_len = request->host_header_len;
            request->port = request->host_header_port;
            request->has_port = request->host_header_has_port;
        }
    } else if (parser->has_host_header) {
        if (request->host_len != request->host_header_len ||
            (request->host_len > 0 &&
             memcmp(request->host, request->host_header, request->host_len) != 0)) {
            return janus_http_parser_fail(parser, 400, "Host header does not match request target");
        }
        if (request->has_port && request->host_header_has_port &&
            request->port != request->host_header_port) {
            return janus_http_parser_fail(parser, 400, "Host port does not match request target");
        }
    }

    request->host_present = parser->has_host_header;

    if (request->version == JANUS_HTTP_VERSION_11) {
        request->keep_alive = !parser->connection_close;
    } else {
        request->keep_alive = parser->connection_keep_alive && !parser->connection_close;
    }

    if (parser->connection_close && parser->connection_upgrade) {
        return janus_http_parser_fail(parser, 400, "Connection cannot be both close and upgrade");
    }
    if (parser->connection_upgrade && parser->has_upgrade_value) {
        request->upgrade_requested = true;
        request->keep_alive = true;
    }

    return 0;
}

int janus_http_parser_init(janus_http_parser_t *parser, janus_pool_t *pool,
                           const janus_http_limits_t *limits) {
    size_t request_line_limit;
    size_t header_line_limit;
    size_t capacity;

    if (parser == NULL || pool == NULL || limits == NULL) {
        return -EINVAL;
    }

    memset(parser, 0, sizeof(*parser));
    parser->limits = *limits;
    parser->pool = pool;
    parser->state = JANUS_HTTP_PARSER_REQUEST_LINE;
    janus_http_request_init(&parser->request, pool);
    parser->request.headers.allow_underscore = limits->allow_underscore_headers;
    janus_error_clear(&parser->error);

    request_line_limit = janus_http_parser_effective_limit(limits->max_request_line);
    header_line_limit = janus_http_parser_effective_limit(limits->max_header_line);
    capacity = request_line_limit > header_line_limit ? request_line_limit : header_line_limit;
    if (capacity < 2u) {
        capacity = 2u;
    }
    if (capacity > SIZE_MAX - 2u) {
        return -EOVERFLOW;
    }

    if (janus_buffer_init(&parser->line, capacity + 2u) != 0) {
        return -ENOMEM;
    }
    return 0;
}

void janus_http_parser_destroy(janus_http_parser_t *parser) {
    if (parser == NULL) {
        return;
    }
    janus_buffer_free(&parser->line);
}

void janus_http_parser_reset(janus_http_parser_t *parser) {
    if (parser == NULL) {
        return;
    }

    janus_http_request_reset(&parser->request);
    parser->request.headers.allow_underscore = parser->limits.allow_underscore_headers;
    janus_buffer_clear(&parser->line);
    parser->state = JANUS_HTTP_PARSER_REQUEST_LINE;
    parser->total_header_bytes = 0;
    parser->header_count = 0;
    parser->pending_cr = false;
    parser->has_host_header = false;
    parser->has_content_length = false;
    parser->has_transfer_encoding = false;
    parser->has_upgrade_value = false;
    parser->connection_close = false;
    parser->connection_keep_alive = false;
    parser->connection_upgrade = false;
    parser->error_status = 0;
    janus_error_clear(&parser->error);
}

int janus_http_parser_execute(janus_http_parser_t *parser, const char *data, size_t length,
                              size_t *consumed) {
    size_t index = 0;

    if (parser == NULL || consumed == NULL || (data == NULL && length > 0)) {
        return JANUS_HTTP_PARSE_ERROR;
    }

    *consumed = 0;

    if (parser->state == JANUS_HTTP_PARSER_DONE) {
        return JANUS_HTTP_PARSE_HEADERS_DONE;
    }
    if (parser->state == JANUS_HTTP_PARSER_ERROR) {
        return JANUS_HTTP_PARSE_ERROR;
    }

    while (index < length) {
        unsigned char byte = (unsigned char)data[index];

        if (parser->pending_cr) {
            size_t line_len;
            const char *line;

            if (byte != '\n') {
                (void)janus_http_parser_fail(parser, 400, "bare CR in request");
                *consumed = index;
                return JANUS_HTTP_PARSE_ERROR;
            }
            if (janus_http_parser_account_header_byte(parser) != 0) {
                *consumed = index;
                return JANUS_HTTP_PARSE_ERROR;
            }

            parser->pending_cr = false;
            line_len = janus_buffer_length(&parser->line);
            line = (const char *)janus_buffer_data(&parser->line);

            if (parser->state == JANUS_HTTP_PARSER_REQUEST_LINE) {
                if (janus_http_parser_parse_request_line(parser, line, line_len) != 0) {
                    *consumed = index + 1u;
                    return JANUS_HTTP_PARSE_ERROR;
                }
                parser->state = JANUS_HTTP_PARSER_HEADERS;
            } else {
                if (line_len == 0) {
                    if (janus_http_parser_finalize_headers(parser) != 0) {
                        *consumed = index + 1u;
                        return JANUS_HTTP_PARSE_ERROR;
                    }
                    parser->state = JANUS_HTTP_PARSER_DONE;
                    *consumed = index + 1u;
                    return JANUS_HTTP_PARSE_HEADERS_DONE;
                }

                if (janus_http_parser_parse_header_line(parser, line, line_len) != 0) {
                    *consumed = index + 1u;
                    return JANUS_HTTP_PARSE_ERROR;
                }
                parser->header_count++;
                if (parser->limits.max_header_count != JANUS_HTTP_LIMIT_UNLIMITED &&
                    parser->header_count > parser->limits.max_header_count) {
                    (void)janus_http_parser_fail(parser, 431, "too many header fields");
                    *consumed = index + 1u;
                    return JANUS_HTTP_PARSE_ERROR;
                }
            }

            janus_buffer_clear(&parser->line);
            index++;
            continue;
        }

        if (byte == '\n') {
            (void)janus_http_parser_fail(parser, 400, "bare LF in request");
            *consumed = index;
            return JANUS_HTTP_PARSE_ERROR;
        }

        if (janus_http_parser_account_header_byte(parser) != 0) {
            *consumed = index;
            return JANUS_HTTP_PARSE_ERROR;
        }

        if (byte == '\r') {
            parser->pending_cr = true;
            index++;
            continue;
        }

        if (janus_buffer_append_byte(&parser->line, byte) != 0) {
            (void)janus_http_parser_fail(parser, 500, "out of memory buffering request line");
            *consumed = index;
            return JANUS_HTTP_PARSE_ERROR;
        }

        {
            size_t limit = janus_http_parser_line_limit(parser);

            if (janus_buffer_length(&parser->line) > limit) {
                if (parser->state == JANUS_HTTP_PARSER_REQUEST_LINE) {
                    (void)janus_http_parser_fail(parser, 414, "request line too long");
                } else {
                    (void)janus_http_parser_fail(parser, 431, "header line too long");
                }
                *consumed = index + 1u;
                return JANUS_HTTP_PARSE_ERROR;
            }
        }

        index++;
    }

    *consumed = length;
    return JANUS_HTTP_PARSE_NEED_MORE;
}

const janus_http_request_t *janus_http_parser_request(const janus_http_parser_t *parser) {
    return parser != NULL ? &parser->request : NULL;
}

int janus_http_parser_error_status(const janus_http_parser_t *parser) {
    return parser != NULL ? parser->error_status : 0;
}

const janus_error_t *janus_http_parser_error(const janus_http_parser_t *parser) {
    return parser != NULL ? &parser->error : NULL;
}
