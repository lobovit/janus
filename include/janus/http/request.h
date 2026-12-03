/*
 * request.h - Parsed HTTP/1.x request.
 *
 * All strings point into the request pool. The raw target is preserved, the
 * normalized path is separate, and body framing is explicit.
 */
#ifndef JANUS_HTTP_REQUEST_H
#define JANUS_HTTP_REQUEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/mem_pool.h"
#include "janus/http/headers.h"
#include "janus/http/method.h"
#include "janus/http/uri.h"

enum janus_http_body_mode {
    JANUS_HTTP_BODY_NONE = 0,
    JANUS_HTTP_BODY_CONTENT_LENGTH,
    JANUS_HTTP_BODY_CHUNKED,
};

typedef struct janus_http_request {
    enum janus_http_method method;
    const char *method_name;
    size_t method_len;
    enum janus_http_version version;

    enum janus_http_target_form target_form;
    const char *target;
    size_t target_len;
    const char *scheme;
    size_t scheme_len;
    const char *host;
    size_t host_len;
    uint16_t port;
    bool has_port;
    const char *path;
    size_t path_len;
    const char *query;
    size_t query_len;

    janus_http_headers_t headers;

    enum janus_http_body_mode body_mode;
    uint64_t content_length;

    bool keep_alive;
    bool expect_continue;
    bool upgrade_requested;
    const char *upgrade;
    size_t upgrade_len;

    bool host_present;
    const char *host_header;
    size_t host_header_len;
    uint16_t host_header_port;
    bool host_header_has_port;

    const char *request_id;
    size_t request_id_len;

    janus_pool_t *pool;
} janus_http_request_t;

void janus_http_request_init(janus_http_request_t *request, janus_pool_t *pool);
void janus_http_request_reset(janus_http_request_t *request);

/**
 * janus_http_request_assign_id - Preserve or generate a request identifier.
 *
 * Uses an incoming X-Request-ID up to 128 bytes; otherwise generates one and
 * appends it to the request headers so it is forwarded upstream.
 */
void janus_http_request_assign_id(janus_http_request_t *request);

#endif /* JANUS_HTTP_REQUEST_H */
