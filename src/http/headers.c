#include "janus/http/headers.h"

#include <errno.h>
#include <string.h>

static unsigned char janus_http_ascii_lower(unsigned char value) {
    if (value >= 'A' && value <= 'Z') {
        return (unsigned char)(value + ('a' - 'A'));
    }
    return value;
}

static bool janus_http_is_tchar(unsigned char value, bool allow_underscore) {
    if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
        (value >= '0' && value <= '9')) {
        return true;
    }

    switch (value) {
        case '!':
        case '#':
        case '$':
        case '%':
        case '&':
        case '\'':
        case '*':
        case '+':
        case '-':
        case '.':
        case '^':
        case '`':
        case '|':
        case '~':
            return true;
        case '_':
            return allow_underscore;
        default:
            return false;
    }
}

static uint64_t janus_http_header_hash(const char *name, size_t name_len) {
    uint64_t hash = 1469598103934665603ULL;
    size_t index;

    for (index = 0; index < name_len; index++) {
        hash ^= (uint64_t)janus_http_ascii_lower((unsigned char)name[index]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

static bool janus_http_ascii_equal_ci(const char *left, size_t left_len, const char *right,
                                      size_t right_len) {
    size_t index;

    if (left_len != right_len) {
        return false;
    }

    for (index = 0; index < left_len; index++) {
        if (janus_http_ascii_lower((unsigned char)left[index]) !=
            janus_http_ascii_lower((unsigned char)right[index])) {
            return false;
        }
    }
    return true;
}

static void janus_http_skip_ows(const char *value, size_t length, size_t *index) {
    while (*index < length && (value[*index] == ' ' || value[*index] == '\t')) {
        (*index)++;
    }
}

void janus_http_headers_init(janus_http_headers_t *headers, janus_pool_t *pool) {
    if (headers == NULL) {
        return;
    }

    headers->head = NULL;
    headers->tail = NULL;
    headers->count = 0;
    headers->bytes = 0;
    headers->pool = pool;
    headers->allow_underscore = false;
}

void janus_http_headers_clear(janus_http_headers_t *headers) {
    if (headers == NULL) {
        return;
    }

    headers->head = NULL;
    headers->tail = NULL;
    headers->count = 0;
    headers->bytes = 0;
}

bool janus_http_header_name_valid(const char *name, size_t name_len, bool allow_underscore) {
    size_t index;

    if (name == NULL || name_len == 0) {
        return false;
    }

    for (index = 0; index < name_len; index++) {
        if (!janus_http_is_tchar((unsigned char)name[index], allow_underscore)) {
            return false;
        }
    }
    return true;
}

bool janus_http_header_value_valid(const char *value, size_t value_len) {
    size_t index;

    if (value == NULL) {
        return value_len == 0;
    }
    if (value_len != 0) {
        if (value[0] == ' ' || value[0] == '\t' || value[value_len - 1u] == ' ' ||
            value[value_len - 1u] == '\t') {
            return false;
        }
    }

    for (index = 0; index < value_len; index++) {
        unsigned char byte = (unsigned char)value[index];

        if (byte == '\t') {
            continue;
        }
        if (byte < 0x20u || byte == 0x7fu) {
            return false;
        }
    }
    return true;
}

bool janus_http_token_list_valid(const char *value, size_t value_len) {
    size_t index = 0;

    if (value == NULL) {
        return false;
    }

    janus_http_skip_ows(value, value_len, &index);
    if (index >= value_len) {
        return false;
    }

    while (index < value_len) {
        size_t token_start = index;

        while (index < value_len && janus_http_is_tchar((unsigned char)value[index], true)) {
            index++;
        }
        if (index == token_start) {
            return false;
        }

        janus_http_skip_ows(value, value_len, &index);
        if (index >= value_len) {
            return true;
        }
        if (value[index] != ',') {
            return false;
        }
        index++;
        janus_http_skip_ows(value, value_len, &index);
        if (index >= value_len) {
            return false;
        }
    }

    return true;
}

bool janus_http_token_list_contains(const char *value, size_t value_len, const char *token) {
    size_t index = 0;
    size_t token_len;

    if (value == NULL || token == NULL) {
        return false;
    }

    token_len = strlen(token);

    while (index < value_len) {
        size_t start;

        while (index < value_len &&
               (value[index] == ' ' || value[index] == '\t' || value[index] == ',')) {
            index++;
        }
        if (index >= value_len) {
            break;
        }

        start = index;
        while (index < value_len && janus_http_is_tchar((unsigned char)value[index], true)) {
            index++;
        }

        if (janus_http_ascii_equal_ci(value + start, index - start, token, token_len)) {
            return true;
        }

        while (index < value_len && value[index] != ',') {
            index++;
        }
    }

    return false;
}

bool janus_http_header_name_equals(const char *name, size_t name_len, const char *expected) {
    size_t expected_len;

    if (name == NULL || expected == NULL) {
        return false;
    }

    expected_len = strlen(expected);
    return janus_http_ascii_equal_ci(name, name_len, expected, expected_len);
}

int janus_http_headers_add(janus_http_headers_t *headers, const char *name, size_t name_len,
                           const char *value, size_t value_len) {
    janus_http_header_t *header;
    char *name_copy;
    char *value_copy;
    size_t entry_bytes;

    if (headers == NULL || headers->pool == NULL) {
        return -EINVAL;
    }
    if (!janus_http_header_name_valid(name, name_len, headers->allow_underscore)) {
        return -EINVAL;
    }
    if (!janus_http_header_value_valid(value, value_len)) {
        return -EINVAL;
    }
    if (name_len > SIZE_MAX - 1u || value_len > SIZE_MAX - 1u) {
        return -EOVERFLOW;
    }
    if (name_len > SIZE_MAX - value_len) {
        return -EOVERFLOW;
    }

    entry_bytes = name_len + value_len;
    if (headers->bytes > SIZE_MAX - entry_bytes) {
        return -EOVERFLOW;
    }

    name_copy = (char *)janus_pool_alloc(headers->pool, name_len + 1u);
    if (name_copy == NULL) {
        return -ENOMEM;
    }
    value_copy = (char *)janus_pool_alloc(headers->pool, value_len + 1u);
    if (value_copy == NULL) {
        return -ENOMEM;
    }
    header = (janus_http_header_t *)janus_pool_alloc(headers->pool, sizeof(*header));
    if (header == NULL) {
        return -ENOMEM;
    }

    memcpy(name_copy, name, name_len);
    name_copy[name_len] = '\0';
    if (value_len > 0) {
        memcpy(value_copy, value, value_len);
    }
    value_copy[value_len] = '\0';

    header->next = NULL;
    header->name = name_copy;
    header->name_len = name_len;
    header->value = value_copy;
    header->value_len = value_len;
    header->name_hash = janus_http_header_hash(name, name_len);

    if (headers->tail == NULL) {
        headers->head = header;
    } else {
        headers->tail->next = header;
    }
    headers->tail = header;

    headers->count++;
    headers->bytes += entry_bytes;
    return 0;
}

const janus_http_header_t *janus_http_headers_get(const janus_http_headers_t *headers,
                                                  const char *name, size_t name_len) {
    const janus_http_header_t *header;
    uint64_t hash;

    if (headers == NULL || name == NULL || name_len == 0) {
        return NULL;
    }

    hash = janus_http_header_hash(name, name_len);

    for (header = headers->head; header != NULL; header = header->next) {
        if (header->name_hash == hash &&
            janus_http_ascii_equal_ci(header->name, header->name_len, name, name_len)) {
            return header;
        }
    }
    return NULL;
}

const janus_http_header_t *janus_http_headers_get_cstr(const janus_http_headers_t *headers,
                                                       const char *name) {
    if (name == NULL) {
        return NULL;
    }
    return janus_http_headers_get(headers, name, strlen(name));
}

size_t janus_http_headers_count(const janus_http_headers_t *headers) {
    return headers != NULL ? headers->count : 0;
}

size_t janus_http_headers_bytes(const janus_http_headers_t *headers) {
    return headers != NULL ? headers->bytes : 0;
}

bool janus_http_headers_contains_token(const janus_http_headers_t *headers, const char *name,
                                       size_t name_len, const char *token) {
    const janus_http_header_t *header;

    if (headers == NULL || name == NULL || token == NULL) {
        return false;
    }

    for (header = headers->head; header != NULL; header = header->next) {
        if (janus_http_ascii_equal_ci(header->name, header->name_len, name, name_len) &&
            janus_http_token_list_contains(header->value, header->value_len, token)) {
            return true;
        }
    }
    return false;
}
