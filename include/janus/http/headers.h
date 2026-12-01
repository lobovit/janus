/*
 * headers.h - Validated, case-insensitive HTTP header list.
 *
 * Header names and values are validated before insertion. It is impossible to
 * add a header containing CR, LF or NUL through this API, which prevents
 * response splitting and log/header injection at the source.
 */
#ifndef JANUS_HTTP_HEADERS_H
#define JANUS_HTTP_HEADERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/mem_pool.h"

typedef struct janus_http_header {
    struct janus_http_header *next;
    const char *name;
    size_t name_len;
    const char *value;
    size_t value_len;
    uint64_t name_hash;
} janus_http_header_t;

typedef struct janus_http_headers {
    janus_http_header_t *head;
    janus_http_header_t *tail;
    size_t count;
    size_t bytes;
    janus_pool_t *pool;
    bool allow_underscore;
} janus_http_headers_t;

void janus_http_headers_init(janus_http_headers_t *headers, janus_pool_t *pool);
void janus_http_headers_clear(janus_http_headers_t *headers);

/**
 * janus_http_headers_add - Validate, copy and append a header.
 * @headers: header list.
 * @name: header name bytes.
 * @name_len: name length.
 * @value: value bytes (may be NULL only when @value_len is zero).
 * @value_len: value length.
 *
 * Return: 0 on success, -EINVAL for invalid input, -ENOMEM on allocation
 * failure, -EOVERFLOW on size overflow.
 */
int janus_http_headers_add(janus_http_headers_t *headers, const char *name, size_t name_len,
                           const char *value, size_t value_len);

const janus_http_header_t *janus_http_headers_get(const janus_http_headers_t *headers,
                                                  const char *name, size_t name_len);
const janus_http_header_t *janus_http_headers_get_cstr(const janus_http_headers_t *headers,
                                                       const char *name);

size_t janus_http_headers_count(const janus_http_headers_t *headers);
size_t janus_http_headers_bytes(const janus_http_headers_t *headers);

bool janus_http_header_name_valid(const char *name, size_t name_len, bool allow_underscore);
bool janus_http_header_value_valid(const char *value, size_t value_len);
bool janus_http_token_list_valid(const char *value, size_t value_len);
bool janus_http_token_list_contains(const char *value, size_t value_len, const char *token);
bool janus_http_header_name_equals(const char *name, size_t name_len, const char *expected);
bool janus_http_headers_contains_token(const janus_http_headers_t *headers, const char *name,
                                       size_t name_len, const char *token);

#endif /* JANUS_HTTP_HEADERS_H */
