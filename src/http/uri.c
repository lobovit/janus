#include "janus/http/uri.h"

#include <errno.h>
#include <string.h>

static unsigned char janus_http_uri_lower(unsigned char value) {
    if (value >= 'A' && value <= 'Z') {
        return (unsigned char)(value + ('a' - 'A'));
    }
    return value;
}

static bool janus_http_uri_is_alpha(unsigned char value) {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z');
}

static bool janus_http_uri_is_digit(unsigned char value) {
    return value >= '0' && value <= '9';
}

static bool janus_http_uri_is_alnum(unsigned char value) {
    return janus_http_uri_is_alpha(value) || janus_http_uri_is_digit(value);
}

static bool janus_http_uri_is_hex(unsigned char value) {
    return janus_http_uri_is_digit(value) || (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

static unsigned int janus_http_uri_hex_value(unsigned char value) {
    if (value >= '0' && value <= '9') {
        return (unsigned int)(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return (unsigned int)(value - 'a') + 10u;
    }
    return (unsigned int)(value - 'A') + 10u;
}

static bool janus_http_uri_percent_valid(const char *value, size_t length) {
    size_t index;

    for (index = 0; index < length; index++) {
        if (value[index] == '%') {
            if (index + 2 >= length || !janus_http_uri_is_hex((unsigned char)value[index + 1]) ||
                !janus_http_uri_is_hex((unsigned char)value[index + 2])) {
                return false;
            }
            index += 2;
        }
    }
    return true;
}

static int janus_http_uri_copy(janus_pool_t *pool, const char *source, size_t length,
                               const char **out, size_t *out_length) {
    char *copy;

    if (length > SIZE_MAX - 1u) {
        return -EOVERFLOW;
    }
    copy = (char *)janus_pool_alloc(pool, length + 1u);
    if (copy == NULL) {
        return -ENOMEM;
    }
    if (length > 0) {
        memcpy(copy, source, length);
    }
    copy[length] = '\0';
    *out = copy;
    *out_length = length;
    return 0;
}

static int janus_http_uri_copy_lower(janus_pool_t *pool, const char *source, size_t length,
                                     const char **out, size_t *out_length) {
    char *copy;
    size_t index;

    if (length > SIZE_MAX - 1u) {
        return -EOVERFLOW;
    }
    copy = (char *)janus_pool_alloc(pool, length + 1u);
    if (copy == NULL) {
        return -ENOMEM;
    }
    for (index = 0; index < length; index++) {
        copy[index] = (char)janus_http_uri_lower((unsigned char)source[index]);
    }
    copy[length] = '\0';
    *out = copy;
    *out_length = length;
    return 0;
}

static bool janus_http_uri_parse_port(const char *text, size_t length, uint16_t *port) {
    uint32_t value = 0;
    size_t index;

    if (length == 0 || length > 5) {
        return false;
    }

    for (index = 0; index < length; index++) {
        if (!janus_http_uri_is_digit((unsigned char)text[index])) {
            return false;
        }
        value = (value * 10u) + (uint32_t)(text[index] - '0');
    }

    if (value == 0 || value > 65535u) {
        return false;
    }
    *port = (uint16_t)value;
    return true;
}

static bool janus_http_uri_validate_ipv4(const char *text, size_t length) {
    size_t index = 0;
    size_t part = 0;

    while (index < length) {
        size_t start = index;
        uint32_t value = 0;

        while (index < length && text[index] != '.') {
            unsigned char byte = (unsigned char)text[index];

            if (!janus_http_uri_is_digit(byte)) {
                return false;
            }
            if (index == start && byte == '0' && index + 1 < length && text[index + 1] != '.') {
                return false;
            }
            value = (value * 10u) + (uint32_t)(byte - '0');
            if (value > 255u) {
                return false;
            }
            index++;
        }

        if (index == start) {
            return false;
        }
        part++;
        if (index < length) {
            index++;
            if (index == length) {
                return false;
            }
        }
    }

    return part == 4;
}

static int janus_http_uri_parse_groups(const char *text, size_t length, bool allow_ipv4,
                                       size_t *out_count) {
    size_t index = 0;
    size_t count = 0;

    while (index < length) {
        size_t start = index;
        size_t group_length;
        bool has_dot = false;

        while (index < length && text[index] != ':') {
            if (text[index] == '.') {
                has_dot = true;
            }
            index++;
        }
        group_length = index - start;

        if (group_length == 0) {
            return -EINVAL;
        }

        if (has_dot) {
            if (!allow_ipv4 || index != length ||
                !janus_http_uri_validate_ipv4(text + start, group_length)) {
                return -EINVAL;
            }
            count += 2;
        } else {
            size_t digit_index;

            if (group_length > 4) {
                return -EINVAL;
            }
            for (digit_index = 0; digit_index < group_length; digit_index++) {
                if (!janus_http_uri_is_hex((unsigned char)text[start + digit_index])) {
                    return -EINVAL;
                }
            }
            count++;
        }

        if (index < length) {
            index++;
            if (index == length) {
                return -EINVAL;
            }
        }
    }

    *out_count = count;
    return 0;
}

static bool janus_http_uri_validate_ipv6(const char *text, size_t length) {
    size_t index;
    size_t double_colon = SIZE_MAX;

    if (length == 0 || length > 45) {
        return false;
    }

    for (index = 0; index + 1 < length; index++) {
        if (text[index] == ':' && text[index + 1] == ':') {
            if (double_colon != SIZE_MAX) {
                return false;
            }
            double_colon = index;
            index++;
        }
    }

    if (double_colon == SIZE_MAX) {
        size_t count = 0;
        return janus_http_uri_parse_groups(text, length, true, &count) == 0 && count == 8;
    }

    {
        size_t left_count = 0;
        size_t right_count = 0;
        size_t left_length = double_colon;
        size_t right_start = double_colon + 2;
        size_t right_length = length - right_start;

        if (left_length > 0 &&
            janus_http_uri_parse_groups(text, left_length, false, &left_count) != 0) {
            return false;
        }
        if (right_length > 0 && janus_http_uri_parse_groups(text + right_start, right_length, true,
                                                            &right_count) != 0) {
            return false;
        }
        return left_count + right_count < 8;
    }
}

static bool janus_http_uri_validate_reg_name(const char *text, size_t length) {
    size_t index;
    size_t label_length = 0;

    if (length == 0 || length > 255) {
        return false;
    }

    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];

        if (byte == '.') {
            if (label_length == 0) {
                return false;
            }
            label_length = 0;
            continue;
        }
        if (!janus_http_uri_is_alnum(byte) && byte != '-' && byte != '_') {
            return false;
        }
        label_length++;
        if (label_length > 63) {
            return false;
        }
    }

    if (label_length == 0 && text[length - 1] != '.') {
        return false;
    }
    return true;
}

int janus_http_validate_host(const char *host, size_t host_len, const janus_http_limits_t *limits,
                             janus_pool_t *pool, const char **out_host, size_t *out_host_len,
                             uint16_t *out_port, bool *out_has_port, janus_error_t *err) {
    size_t host_part_len;
    const char *port_text = NULL;
    size_t port_len = 0;
    uint16_t port = 0;
    bool has_port = false;
    size_t index;

    if (host == NULL || host_len == 0 || limits == NULL || pool == NULL || out_host == NULL ||
        out_host_len == NULL || out_port == NULL || out_has_port == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "invalid host validation arguments");
        return -EINVAL;
    }

    if (host_len > limits->max_host_length) {
        JANUS_ERROR_SET(err, -E2BIG, "host exceeds %zu bytes", limits->max_host_length);
        return -E2BIG;
    }

    for (index = 0; index < host_len; index++) {
        unsigned char byte = (unsigned char)host[index];

        if (byte <= 0x20u || byte >= 0x7fu) {
            JANUS_ERROR_SET(err, -EINVAL, "host contains whitespace or non-ASCII bytes");
            return -EINVAL;
        }
    }

    if (host[0] == '[') {
        const char *closing = (const char *)memchr(host, ']', host_len);

        if (closing == NULL) {
            JANUS_ERROR_SET(err, -EINVAL, "unterminated IPv6 literal");
            return -EINVAL;
        }

        host_part_len = (size_t)(closing - host) + 1u;
        if (host_part_len <= 2u) {
            JANUS_ERROR_SET(err, -EINVAL, "empty IPv6 literal");
            return -EINVAL;
        }
        if (!janus_http_uri_validate_ipv6(host + 1, host_part_len - 2u)) {
            JANUS_ERROR_SET(err, -EINVAL, "invalid IPv6 literal");
            return -EINVAL;
        }

        if (host_part_len < host_len) {
            if (host[host_part_len] != ':') {
                JANUS_ERROR_SET(err, -EINVAL, "invalid IPv6 authority suffix");
                return -EINVAL;
            }
            port_text = host + host_part_len + 1u;
            port_len = host_len - host_part_len - 1u;
            if (port_len == 0) {
                JANUS_ERROR_SET(err, -EINVAL, "empty port");
                return -EINVAL;
            }
        }
    } else {
        const char *colon = (const char *)memchr(host, ':', host_len);

        if (colon != NULL) {
            size_t colon_index = (size_t)(colon - host);

            if (memchr(colon + 1, ':', host_len - colon_index - 1u) != NULL) {
                JANUS_ERROR_SET(err, -EINVAL, "unbracketed IPv6 literal");
                return -EINVAL;
            }
            host_part_len = colon_index;
            port_text = colon + 1;
            port_len = host_len - colon_index - 1u;
            if (port_len == 0) {
                JANUS_ERROR_SET(err, -EINVAL, "empty port");
                return -EINVAL;
            }
        } else {
            host_part_len = host_len;
        }

        if (!janus_http_uri_validate_reg_name(host, host_part_len)) {
            JANUS_ERROR_SET(err, -EINVAL, "invalid host name");
            return -EINVAL;
        }
    }

    if (port_text != NULL) {
        if (!janus_http_uri_parse_port(port_text, port_len, &port)) {
            JANUS_ERROR_SET(err, -EINVAL, "invalid port");
            return -EINVAL;
        }
        has_port = true;
    }

    if (janus_http_uri_copy_lower(pool, host, host_part_len, out_host, out_host_len) != 0) {
        JANUS_ERROR_SET(err, -ENOMEM, "out of memory copying host");
        return -ENOMEM;
    }

    *out_port = port;
    *out_has_port = has_port;
    return 0;
}

static int janus_http_uri_normalize_path(const char *path, size_t path_len, bool merge_slashes,
                                         janus_pool_t *pool, const char **out_path,
                                         size_t *out_path_len, janus_error_t *err) {
    char *decoded;
    char *output;
    size_t *starts;
    size_t decoded_len = 0;
    size_t output_len = 0;
    size_t depth = 0;
    size_t index;

    if (path_len == 0 || path[0] != '/') {
        JANUS_ERROR_SET(err, -EINVAL, "path must start with '/'");
        return -EINVAL;
    }
    if (path_len > SIZE_MAX - 1u) {
        JANUS_ERROR_SET(err, -EOVERFLOW, "path too large");
        return -EOVERFLOW;
    }

    decoded = (char *)janus_pool_alloc(pool, path_len + 1u);
    if (decoded == NULL) {
        JANUS_ERROR_SET(err, -ENOMEM, "out of memory decoding path");
        return -ENOMEM;
    }

    for (index = 0; index < path_len; index++) {
        unsigned char byte = (unsigned char)path[index];

        if (byte == '%') {
            unsigned int high;
            unsigned int low;
            unsigned int value;

            if (index + 2 >= path_len || !janus_http_uri_is_hex((unsigned char)path[index + 1]) ||
                !janus_http_uri_is_hex((unsigned char)path[index + 2])) {
                JANUS_ERROR_SET(err, -EINVAL, "invalid percent escape in path");
                return -EINVAL;
            }
            high = janus_http_uri_hex_value((unsigned char)path[index + 1]);
            low = janus_http_uri_hex_value((unsigned char)path[index + 2]);
            value = (high << 4) | low;
            index += 2;
            byte = (unsigned char)value;
        }

        if (byte == '\0' || byte == '\\' || byte < 0x20u || byte == 0x7fu) {
            JANUS_ERROR_SET(err, -EINVAL, "path contains a forbidden byte");
            return -EINVAL;
        }
        decoded[decoded_len++] = (char)byte;
    }
    decoded[decoded_len] = '\0';

    if (decoded_len == 0 || decoded[0] != '/') {
        JANUS_ERROR_SET(err, -EINVAL, "decoded path must start with '/'");
        return -EINVAL;
    }

    if (merge_slashes && decoded_len > 1u) {
        size_t write_index = 1;

        for (index = 1; index < decoded_len; index++) {
            if (decoded[index] == '/' && decoded[write_index - 1u] == '/') {
                continue;
            }
            decoded[write_index++] = decoded[index];
        }
        decoded_len = write_index;
        decoded[decoded_len] = '\0';
    }

    if (decoded_len > (SIZE_MAX / sizeof(size_t)) - 1u) {
        JANUS_ERROR_SET(err, -EOVERFLOW, "path has too many segments");
        return -EOVERFLOW;
    }
    starts = (size_t *)janus_pool_alloc(pool, sizeof(size_t) * (decoded_len + 1u));
    if (starts == NULL) {
        JANUS_ERROR_SET(err, -ENOMEM, "out of memory normalizing path");
        return -ENOMEM;
    }
    if (decoded_len > SIZE_MAX - 2u) {
        JANUS_ERROR_SET(err, -EOVERFLOW, "path too large");
        return -EOVERFLOW;
    }
    output = (char *)janus_pool_alloc(pool, decoded_len + 2u);
    if (output == NULL) {
        JANUS_ERROR_SET(err, -ENOMEM, "out of memory normalizing path");
        return -ENOMEM;
    }

    index = 1;
    while (index < decoded_len) {
        size_t segment_start = index;
        size_t segment_length;
        bool is_last;
        bool is_dot;
        bool is_dot_dot;

        while (index < decoded_len && decoded[index] != '/') {
            index++;
        }
        segment_length = index - segment_start;
        is_last = index == decoded_len;
        is_dot = segment_length == 1u && decoded[segment_start] == '.';
        is_dot_dot = segment_length == 2u && decoded[segment_start] == '.' &&
                     decoded[segment_start + 1u] == '.';

        if (is_dot) {
            if (is_last && (output_len == 0 || output[output_len - 1u] != '/')) {
                output[output_len++] = '/';
            }
        } else if (is_dot_dot) {
            if (depth == 0) {
                JANUS_ERROR_SET(err, -EINVAL, "path escapes the root");
                return -EINVAL;
            }
            output_len = starts[--depth];
            if (is_last && (output_len == 0 || output[output_len - 1u] != '/')) {
                output[output_len++] = '/';
            }
        } else {
            size_t slash_position = output_len;

            if (output_len == SIZE_MAX) {
                JANUS_ERROR_SET(err, -EOVERFLOW, "path too large");
                return -EOVERFLOW;
            }
            output[output_len++] = '/';
            if (segment_length > 0) {
                if (output_len > SIZE_MAX - segment_length) {
                    JANUS_ERROR_SET(err, -EOVERFLOW, "path too large");
                    return -EOVERFLOW;
                }
                memcpy(output + output_len, decoded + segment_start, segment_length);
                output_len += segment_length;
            }
            starts[depth++] = slash_position;
        }

        if (index < decoded_len) {
            index++;
        }
    }

    if (decoded_len > 1u && decoded[decoded_len - 1u] == '/') {
        output[output_len++] = '/';
    }

    if (output_len == 0) {
        output[output_len++] = '/';
    }
    output[output_len] = '\0';

    *out_path = output;
    *out_path_len = output_len;
    return 0;
}

int janus_http_uri_parse(janus_http_uri_t *uri, const char *target, size_t target_len,
                         enum janus_http_method method, const janus_http_limits_t *limits,
                         janus_pool_t *pool, janus_error_t *err) {
    int result;

    if (uri == NULL || target == NULL || limits == NULL || pool == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "invalid URI parse arguments");
        return -EINVAL;
    }

    memset(uri, 0, sizeof(*uri));

    if (target_len == 0) {
        JANUS_ERROR_SET(err, -EINVAL, "empty request target");
        return -EINVAL;
    }
    if (target_len > limits->max_uri_length) {
        JANUS_ERROR_SET(err, -E2BIG, "request target exceeds %zu bytes", limits->max_uri_length);
        return -E2BIG;
    }

    {
        size_t index;

        for (index = 0; index < target_len; index++) {
            unsigned char byte = (unsigned char)target[index];

            if (byte < 0x21u || byte >= 0x7fu || byte == '#' || byte == '\\') {
                JANUS_ERROR_SET(err, -EINVAL, "invalid byte in request target");
                return -EINVAL;
            }
        }
    }

    result = janus_http_uri_copy(pool, target, target_len, &uri->raw, &uri->raw_len);
    if (result != 0) {
        JANUS_ERROR_SET(err, result, "out of memory copying request target");
        return result;
    }

    if (target_len == 1u && target[0] == '*') {
        if (method != JANUS_HTTP_METHOD_OPTIONS) {
            JANUS_ERROR_SET(err, -EINVAL, "asterisk-form is only valid for OPTIONS");
            return -EINVAL;
        }
        uri->form = JANUS_HTTP_TARGET_FORM_ASTERISK;
        uri->path = uri->raw;
        uri->path_len = 1;
        return 0;
    }

    if (target[0] == '/') {
        size_t query_start = target_len;

        uri->form = JANUS_HTTP_TARGET_FORM_ORIGIN;
        {
            const char *question = (const char *)memchr(target, '?', target_len);

            if (question != NULL) {
                query_start = (size_t)(question - target);
            }
        }
        if (method == JANUS_HTTP_METHOD_CONNECT) {
            JANUS_ERROR_SET(err, -EINVAL, "CONNECT requires authority-form");
            return -EINVAL;
        }
        result = janus_http_uri_normalize_path(target, query_start, limits->merge_slashes, pool,
                                               &uri->path, &uri->path_len, err);
        if (result != 0) {
            return result;
        }
        if (query_start < target_len) {
            size_t query_len = target_len - query_start - 1u;

            if (!janus_http_uri_percent_valid(target + query_start + 1u, query_len)) {
                JANUS_ERROR_SET(err, -EINVAL, "invalid percent escape in query");
                return -EINVAL;
            }
            result = janus_http_uri_copy(pool, target + query_start + 1u, query_len, &uri->query,
                                         &uri->query_len);
            if (result != 0) {
                JANUS_ERROR_SET(err, result, "out of memory copying query");
                return result;
            }
        }
        return 0;
    }

    if (method == JANUS_HTTP_METHOD_CONNECT) {
        result = janus_http_validate_host(target, target_len, limits, pool, &uri->host,
                                          &uri->host_len, &uri->port, &uri->has_port, err);
        if (result != 0) {
            return result;
        }
        if (!uri->has_port) {
            JANUS_ERROR_SET(err, -EINVAL, "CONNECT requires an explicit port");
            return -EINVAL;
        }
        uri->form = JANUS_HTTP_TARGET_FORM_AUTHORITY;
        return 0;
    }

    {
        size_t colon = 0;

        while (colon < target_len && target[colon] != ':' && target[colon] != '/' &&
               target[colon] != '?') {
            colon++;
        }

        if (colon == 0 || colon + 2u >= target_len || target[colon] != ':' ||
            target[colon + 1u] != '/' || target[colon + 2u] != '/') {
            JANUS_ERROR_SET(err, -EINVAL, "invalid request target form");
            return -EINVAL;
        }

        {
            size_t scheme_len = colon;
            size_t index;

            if (!janus_http_uri_is_alpha((unsigned char)target[0])) {
                JANUS_ERROR_SET(err, -EINVAL, "invalid scheme");
                return -EINVAL;
            }
            for (index = 1; index < scheme_len; index++) {
                unsigned char byte = (unsigned char)target[index];

                if (!janus_http_uri_is_alnum(byte) && byte != '+' && byte != '-' && byte != '.') {
                    JANUS_ERROR_SET(err, -EINVAL, "invalid scheme");
                    return -EINVAL;
                }
            }

            result =
                janus_http_uri_copy_lower(pool, target, scheme_len, &uri->scheme, &uri->scheme_len);
            if (result != 0) {
                JANUS_ERROR_SET(err, result, "out of memory copying scheme");
                return result;
            }

            if (!((uri->scheme_len == 4u && memcmp(uri->scheme, "http", 4) == 0) ||
                  (uri->scheme_len == 5u && memcmp(uri->scheme, "https", 5) == 0))) {
                JANUS_ERROR_SET(err, -EINVAL, "unsupported URI scheme");
                return -EINVAL;
            }
        }

        {
            size_t authority_start = colon + 3u;
            size_t authority_end = authority_start;

            while (authority_end < target_len && target[authority_end] != '/' &&
                   target[authority_end] != '?') {
                authority_end++;
            }
            if (authority_end == authority_start) {
                JANUS_ERROR_SET(err, -EINVAL, "empty authority");
                return -EINVAL;
            }

            result = janus_http_validate_host(
                target + authority_start, authority_end - authority_start, limits, pool, &uri->host,
                &uri->host_len, &uri->port, &uri->has_port, err);
            if (result != 0) {
                return result;
            }

            uri->form = JANUS_HTTP_TARGET_FORM_ABSOLUTE;

            if (authority_end == target_len || target[authority_end] == '?') {
                static const char slash[] = "/";

                result = janus_http_uri_copy(pool, slash, 1, &uri->path, &uri->path_len);
            } else {
                size_t query_start = authority_end;

                while (query_start < target_len && target[query_start] != '?') {
                    query_start++;
                }
                result = janus_http_uri_normalize_path(
                    target + authority_end, query_start - authority_end, limits->merge_slashes,
                    pool, &uri->path, &uri->path_len, err);
                if (result != 0) {
                    return result;
                }
                if (query_start < target_len) {
                    size_t query_len = target_len - query_start - 1u;

                    if (!janus_http_uri_percent_valid(target + query_start + 1u, query_len)) {
                        JANUS_ERROR_SET(err, -EINVAL, "invalid percent escape in query");
                        return -EINVAL;
                    }
                    result = janus_http_uri_copy(pool, target + query_start + 1u, query_len,
                                                 &uri->query, &uri->query_len);
                }
            }
            if (result != 0) {
                JANUS_ERROR_SET(err, result, "out of memory normalizing absolute URI");
                return result;
            }
            return 0;
        }
    }
}
