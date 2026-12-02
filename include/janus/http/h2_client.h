/*
 * h2_client.h - Minimal HTTP/2 client for upstream requests.
 *
 * The caller provides an IO object already negotiated for h2 (TLS ALPN or
 * cleartext prior knowledge). Responses are buffered in the caller pool.
 */
#ifndef JANUS_HTTP_H2_CLIENT_H
#define JANUS_HTTP_H2_CLIENT_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/core/mem_pool.h"
#include "janus/http/headers.h"
#include "janus/http/request.h"
#include "janus/platform/io.h"

typedef struct janus_h2_client_response {
    int status;
    janus_http_headers_t headers;
    janus_http_headers_t trailers;
    janus_buffer_t body;
} janus_h2_client_response_t;

void janus_h2_client_response_init(janus_h2_client_response_t *response, janus_pool_t *pool);
void janus_h2_client_response_destroy(janus_h2_client_response_t *response);
int janus_h2_client_request(janus_io_t *io, const janus_http_request_t *request, const char *scheme,
                            const unsigned char *body, size_t body_length,
                            const janus_http_headers_t *trailers, janus_pool_t *pool,
                            janus_h2_client_response_t *response, janus_error_t *error);

#endif /* JANUS_HTTP_H2_CLIENT_H */
