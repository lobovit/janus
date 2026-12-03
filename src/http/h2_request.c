#include "janus/http/h2_request.h"

#include <errno.h>
#include <string.h>

static bool janus_h2_request_field_equals(const janus_h2_header_field_t *field, const char *name) {
    size_t length = strlen(name);

    return field->name_len == length && memcmp(field->name, name, length) == 0;
}

static bool janus_h2_request_value_valid(const janus_h2_header_field_t *field) {
    if (!janus_http_header_value_valid(field->value, field->value_len)) {
        return false;
    }
    if (field->value_len != 0) {
        char first = field->value[0];
        char last = field->value[field->value_len - 1u];

        if (first == ' ' || first == '\t' || last == ' ' || last == '\t') {
            return false;
        }
    }
    return true;
}

static char *janus_h2_request_copy(janus_pool_t *pool, const char *data, size_t length) {
    char *copy = (char *)janus_pool_alloc(pool, length + 1u);

    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, data, length);
    copy[length] = '\0';
    return copy;
}

static int janus_h2_request_parse_content_length(const char *value, size_t length, uint64_t *out) {
    uint64_t result = 0;
    size_t index;

    if (length == 0) {
        return -EINVAL;
    }
    for (index = 0; index < length; index++) {
        unsigned digit;

        if (value[index] < '0' || value[index] > '9') {
            return -EINVAL;
        }
        digit = (unsigned)(value[index] - '0');
        if (result > (UINT64_MAX - digit) / 10u) {
            return -EOVERFLOW;
        }
        result = result * 10u + digit;
    }
    *out = result;
    return 0;
}

int janus_h2_request_from_headers(const janus_h2_header_field_t *fields, size_t count,
                                  bool end_stream, const janus_http_limits_t *limits,
                                  janus_http_request_t *request, janus_error_t *error) {
    const char *method = NULL;
    size_t method_len = 0;
    const char *scheme = NULL;
    size_t scheme_len = 0;
    const char *authority = NULL;
    size_t authority_len = 0;
    const char *path = NULL;
    size_t path_len = 0;
    const char *host_header = NULL;
    size_t host_header_len = 0;
    const char *auth_host = NULL;
    size_t auth_host_len = 0;
    uint16_t auth_port = 0;
    bool auth_has_port = false;
    const char *scheme_value;
    size_t scheme_value_len;
    char *cookie_value = NULL;
    size_t cookie_length = 0;
    size_t cookie_offset = 0;
    const char *host_value = NULL;
    size_t host_value_len = 0;
    bool authority_present;
    bool has_cookie = false;
    bool seen_regular = false;
    bool seen_content_length = false;
    janus_http_limits_t defaults;
    janus_http_uri_t uri;
    enum janus_http_method parsed_method;
    size_t index;
    int result;

    if (fields == NULL || request == NULL || request->pool == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 request arguments");
        return -EINVAL;
    }
    if (limits == NULL) {
        janus_http_limits_defaults(&defaults);
        limits = &defaults;
    }
    if (count > limits->max_header_count) {
        JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 header list too large");
        return -E2BIG;
    }
    janus_http_request_init(request, request->pool);
    request->keep_alive = true;
    (void)end_stream;

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &fields[index];

        if (field->name_len == 0 || field->name[0] == ':' ||
            !janus_h2_request_field_equals(field, "cookie")) {
            continue;
        }
        if (has_cookie) {
            if (cookie_length > SIZE_MAX - 2u) {
                JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 Cookie header too large");
                return -E2BIG;
            }
            cookie_length += 2u;
        }
        if (cookie_length > SIZE_MAX - field->value_len) {
            JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 Cookie header too large");
            return -E2BIG;
        }
        cookie_length += field->value_len;
        has_cookie = true;
    }
    if (cookie_length > limits->max_header_line) {
        JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 Cookie header too large");
        return -E2BIG;
    }
    if (has_cookie) {
        cookie_value = (char *)janus_pool_alloc(request->pool, cookie_length + 1u);
        if (cookie_value == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 Cookie header");
            return -ENOMEM;
        }
    }

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &fields[index];
        size_t name_index;

        if (!janus_h2_request_value_valid(field)) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 field value");
            return -EINVAL;
        }
        if (field->name_len == 0 || field->name[0] == ':') {
            if (seen_regular) {
                JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 pseudo-header after regular header");
                return -EINVAL;
            }
            if (janus_h2_request_field_equals(field, ":method")) {
                if (method != NULL) {
                    JANUS_ERROR_SET(error, -EINVAL, "duplicate HTTP/2 :method");
                    return -EINVAL;
                }
                method = field->value;
                method_len = field->value_len;
            } else if (janus_h2_request_field_equals(field, ":scheme")) {
                if (scheme != NULL) {
                    JANUS_ERROR_SET(error, -EINVAL, "duplicate HTTP/2 :scheme");
                    return -EINVAL;
                }
                scheme = field->value;
                scheme_len = field->value_len;
            } else if (janus_h2_request_field_equals(field, ":authority")) {
                if (authority != NULL) {
                    JANUS_ERROR_SET(error, -EINVAL, "duplicate HTTP/2 :authority");
                    return -EINVAL;
                }
                authority = field->value;
                authority_len = field->value_len;
            } else if (janus_h2_request_field_equals(field, ":path")) {
                if (path != NULL) {
                    JANUS_ERROR_SET(error, -EINVAL, "duplicate HTTP/2 :path");
                    return -EINVAL;
                }
                path = field->value;
                path_len = field->value_len;
            } else {
                JANUS_ERROR_SET(error, -EINVAL, "unknown HTTP/2 pseudo-header");
                return -EINVAL;
            }
            continue;
        }

        seen_regular = true;
        for (name_index = 0; name_index < field->name_len; name_index++) {
            unsigned char ch = (unsigned char)field->name[name_index];

            if (ch >= 'A' && ch <= 'Z') {
                JANUS_ERROR_SET(error, -EINVAL, "uppercase HTTP/2 header name");
                return -EINVAL;
            }
        }
        if (janus_h2_request_field_equals(field, "connection") ||
            janus_h2_request_field_equals(field, "keep-alive") ||
            janus_h2_request_field_equals(field, "proxy-connection") ||
            janus_h2_request_field_equals(field, "transfer-encoding") ||
            janus_h2_request_field_equals(field, "upgrade")) {
            JANUS_ERROR_SET(error, -EINVAL, "connection-specific HTTP/2 header");
            return -EINVAL;
        }
        if (janus_h2_request_field_equals(field, "te") &&
            !(field->value_len == 8u && memcmp(field->value, "trailers", 8) == 0)) {
            JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 TE value must be trailers");
            return -EINVAL;
        }
        if (janus_h2_request_field_equals(field, "host")) {
            if (host_header != NULL) {
                JANUS_ERROR_SET(error, -EINVAL, "duplicate HTTP/2 Host");
                return -EINVAL;
            }
            host_header = field->value;
            host_header_len = field->value_len;
            continue;
        }
        if (janus_h2_request_field_equals(field, "cookie")) {
            if (cookie_offset != 0) {
                memcpy(cookie_value + cookie_offset, "; ", 2);
                cookie_offset += 2u;
            }
            memcpy(cookie_value + cookie_offset, field->value, field->value_len);
            cookie_offset += field->value_len;
            continue;
        }
        if (janus_h2_request_field_equals(field, "content-length")) {
            uint64_t length;

            if (seen_content_length) {
                JANUS_ERROR_SET(error, -EINVAL, "duplicate HTTP/2 Content-Length");
                return -EINVAL;
            }
            result = janus_h2_request_parse_content_length(field->value, field->value_len, &length);
            if (result != 0) {
                JANUS_ERROR_SET(error, result, "invalid HTTP/2 Content-Length");
                return result;
            }
            request->content_length = length;
            request->body_mode =
                length == 0 ? JANUS_HTTP_BODY_NONE : JANUS_HTTP_BODY_CONTENT_LENGTH;
            seen_content_length = true;
        }
        result = janus_http_headers_add(&request->headers, field->name, field->name_len,
                                        field->value, field->value_len);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to add HTTP/2 header");
            return result;
        }
    }

    if (has_cookie) {
        cookie_value[cookie_offset] = '\0';
        result =
            janus_http_headers_add(&request->headers, "cookie", 6, cookie_value, cookie_offset);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to add HTTP/2 Cookie header");
            return result;
        }
    }

    if (method == NULL || method_len == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "missing HTTP/2 :method");
        return -EINVAL;
    }
    parsed_method = janus_http_method_parse(method, method_len);
    request->method = parsed_method;
    request->method_name = janus_h2_request_copy(request->pool, method, method_len);
    if (request->method_name == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 method");
        return -ENOMEM;
    }
    request->method_len = method_len;

    authority_present = authority != NULL && authority_len != 0;
    if (!authority_present) {
        bool asterisk_options = parsed_method == JANUS_HTTP_METHOD_OPTIONS && path != NULL &&
                                path_len == 1u && path[0] == '*';

        if (parsed_method == JANUS_HTTP_METHOD_CONNECT) {
            JANUS_ERROR_SET(error, -EINVAL, "CONNECT requires HTTP/2 :authority");
            return -EINVAL;
        }
        if (host_header != NULL) {
            result = janus_http_validate_host(host_header, host_header_len, limits, request->pool,
                                              &auth_host, &auth_host_len, &auth_port,
                                              &auth_has_port, error);
            if (result != 0) {
                return result;
            }
        } else if (asterisk_options) {
            auth_host = janus_h2_request_copy(request->pool, "", 0);
            if (auth_host == NULL) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating empty HTTP/2 authority");
                return -ENOMEM;
            }
            auth_host_len = 0;
            auth_port = 0;
            auth_has_port = false;
        } else {
            JANUS_ERROR_SET(error, -EINVAL, "missing HTTP/2 :authority and Host");
            return -EINVAL;
        }
    } else {
        result =
            janus_http_validate_host(authority, authority_len, limits, request->pool, &auth_host,
                                     &auth_host_len, &auth_port, &auth_has_port, error);
        if (result != 0) {
            return result;
        }
    }
    for (index = 0; index < auth_host_len; index++) {
        if ((unsigned char)auth_host[index] <= 0x20 || (unsigned char)auth_host[index] == 0x7f) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 :authority");
            return -EINVAL;
        }
    }

    if (parsed_method == JANUS_HTTP_METHOD_CONNECT) {
        if (scheme != NULL || path != NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "CONNECT must omit :scheme and :path");
            return -EINVAL;
        }
        result = janus_http_uri_parse(&uri, authority, authority_len, parsed_method, limits,
                                      request->pool, error);
        scheme_value = "";
        scheme_value_len = 0;
    } else {
        if (scheme == NULL || scheme_len == 0) {
            JANUS_ERROR_SET(error, -EINVAL, "missing HTTP/2 :scheme");
            return -EINVAL;
        }
        if (path == NULL || path_len == 0 ||
            (path[0] != '/' && !(path_len == 1 && path[0] == '*'))) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 :path");
            return -EINVAL;
        }
        if (path_len == 1 && path[0] == '*' && parsed_method != JANUS_HTTP_METHOD_OPTIONS) {
            JANUS_ERROR_SET(error, -EINVAL, "asterisk-form :path requires OPTIONS");
            return -EINVAL;
        }
        result =
            janus_http_uri_parse(&uri, path, path_len, parsed_method, limits, request->pool, error);
        scheme_value = scheme;
        scheme_value_len = scheme_len;
    }
    if (result != 0) {
        return result;
    }

    if (host_header != NULL && authority_present) {
        const char *validated = NULL;
        size_t validated_len = 0;
        uint16_t validated_port = 0;
        bool validated_has_port = false;

        result = janus_http_validate_host(host_header, host_header_len, limits, request->pool,
                                          &validated, &validated_len, &validated_port,
                                          &validated_has_port, error);
        if (result != 0) {
            return result;
        }
        if (validated_len != auth_host_len || memcmp(validated, auth_host, auth_host_len) != 0 ||
            validated_has_port != auth_has_port ||
            (validated_has_port && validated_port != auth_port)) {
            JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 Host does not match :authority");
            return -EINVAL;
        }
    }

    request->target_form = uri.form;
    request->target = uri.raw;
    request->target_len = uri.raw_len;
    request->scheme = janus_h2_request_copy(request->pool, scheme_value, scheme_value_len);
    if (request->scheme == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 scheme");
        return -ENOMEM;
    }
    request->scheme_len = scheme_value_len;
    request->host = auth_host;
    request->host_len = auth_host_len;
    request->port = auth_port;
    request->has_port = auth_has_port;
    request->host_header = auth_host;
    request->host_header_len = auth_host_len;
    request->host_header_port = auth_port;
    request->host_header_has_port = auth_has_port;
    request->host_present = auth_host_len != 0;
    request->path = uri.path;
    request->path_len = uri.path_len;
    request->query = uri.query;
    request->query_len = uri.query_len;

    host_value = authority_present ? authority : host_header;
    host_value_len = authority_present ? authority_len : host_header_len;
    if (host_value_len != 0) {
        result = janus_http_headers_add(&request->headers, "host", 4, host_value, host_value_len);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to add HTTP/2 Host header");
            return result;
        }
    }
    janus_http_request_assign_id(request);
    return 0;
}
