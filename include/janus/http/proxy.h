/*
 * proxy.h - Streaming reverse proxy forwarding.
 *
 * The request body is buffered (bounded by the HTTP body limit) so it can be
 * replayed with Content-Length. The upstream response is parsed, hop-by-hop
 * headers are stripped, framing is normalized and the body is streamed to the
 * client. Client keep-alive is preserved when the response is self-delimited.
 */
#ifndef JANUS_HTTP_PROXY_H
#define JANUS_HTTP_PROXY_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/core/mem_pool.h"
#include "janus/http/h2_response.h"
#include "janus/http/request.h"
#include "janus/http/response.h"
#include "janus/platform/io.h"

/**
 * janus_http_proxy_request - Forward a request to an upstream and stream back.
 * @config: reverse_proxy configuration (must contain at least one upstream).
 * @request: parsed client request.
 * @body: buffered decoded request body (may be NULL when length is zero).
 * @body_length: request body length.
 * @peer: optional client address for X-Forwarded-For.
 * @client_io: client connection.
 * @client_pool: pool used for response header copies.
 * @client_output: client output buffer (must be empty on entry).
 * @logger: optional logger.
 * @status_out: receives the upstream status on success.
 * @keep_alive_out: receives whether the client connection may be reused.
 * @started_out: set true once client response headers were flushed.
 * @error: optional error context.
 *
 * Return: 0 on success, negative errno on failure. When @started_out is true
 * the caller must close the client connection instead of sending an error.
 */
int janus_http_proxy_request(const janus_reverse_proxy_config_t *config,
                             const janus_http_request_t *request, const unsigned char *body,
                             size_t body_length, const char *peer, janus_io_t *client_io,
                             janus_pool_t *client_pool, janus_buffer_t *client_output,
                             janus_logger_t *logger, int *status_out, bool *keep_alive_out,
                             bool *started_out, janus_error_t *error);

/**
 * janus_http_proxy_request_h2 - Forward a request and stream an HTTP/2 response.
 * @client_hpack: connection HPACK encoder.
 * @client_output: HTTP/2 frame output buffer.
 * @stream_id: HTTP/2 stream id.
 * @max_frame_size: peer-advertised maximum frame size.
 *
 * The upstream leg remains HTTP/1.1. Upstream HTTP/2 is not implemented.
 */
int janus_http_proxy_request_h2(const janus_reverse_proxy_config_t *config,
                                const janus_http_request_t *request, const unsigned char *body,
                                size_t body_length, const janus_http_headers_t *trailers,
                                const char *peer, janus_logger_t *logger,
                                janus_h2_response_t *client_response, int *status_out,
                                bool *keep_alive_out, bool *started_out, janus_error_t *error);

typedef struct janus_proxy_async janus_proxy_async_t;

typedef struct janus_proxy_async_response {
    int status;
    const janus_http_headers_t *headers;
    enum janus_http_version version;
    bool chunked;
    bool has_content_length;
    uint64_t content_length;
    bool keep_alive;
} janus_proxy_async_response_t;

janus_proxy_async_t *janus_proxy_async_create(const janus_reverse_proxy_config_t *config,
                                              const janus_http_request_t *request,
                                              const unsigned char *body, size_t body_length,
                                              const janus_http_headers_t *trailers,
                                              const char *peer, bool client_tls, janus_pool_t *pool,
                                              janus_logger_t *logger, janus_error_t *error);
void janus_proxy_async_destroy(janus_proxy_async_t *async);

/**
 * janus_proxy_async_h2_session - Return the HTTP/2 session used by this proxy.
 *
 * The returned pointer is NULL for HTTP/1.1 upstreams. It is opaque and only
 * valid until the async proxy is destroyed or retried.
 */
void *janus_proxy_async_h2_session(const janus_proxy_async_t *async);
bool janus_proxy_async_is_h2(const janus_proxy_async_t *async);
janus_socket_t janus_proxy_async_fd(const janus_proxy_async_t *async);
bool janus_proxy_async_want_read(const janus_proxy_async_t *async);
bool janus_proxy_async_want_write(const janus_proxy_async_t *async);
int janus_proxy_async_step(janus_proxy_async_t *async, bool readable, bool writable,
                           janus_error_t *error);
bool janus_proxy_async_headers_ready(const janus_proxy_async_t *async);
bool janus_proxy_async_response(const janus_proxy_async_t *async,
                                janus_proxy_async_response_t *response);
bool janus_proxy_async_has_buffered(const janus_proxy_async_t *async);
bool janus_proxy_async_body_done(const janus_proxy_async_t *async);
int janus_proxy_async_read_body(janus_proxy_async_t *async, void *buffer, size_t capacity,
                                size_t *produced, bool *done, janus_error_t *error);
const janus_http_headers_t *janus_proxy_async_trailers(const janus_proxy_async_t *async);
int janus_proxy_async_begin_http1(janus_proxy_async_t *async, const janus_http_request_t *request,
                                  janus_http_response_t *response, janus_buffer_t *output,
                                  janus_pool_t *pool, bool *started_out, janus_error_t *error);
int janus_proxy_async_send_h2_headers(janus_proxy_async_t *async, janus_h2_response_t *response,
                                      bool head_only, bool *started_out, janus_error_t *error);
int janus_proxy_async_end_h2(janus_proxy_async_t *async, janus_h2_response_t *response,
                             janus_error_t *error);

/**
 * janus_http_proxy_set_runtime - Apply timeouts and pool limits from config.
 * @config: loaded configuration; NULL restores defaults.
 */
void janus_http_proxy_set_runtime(const janus_config_t *config);

/**
 * janus_http_proxy_start_health - Start active HTTP health checks.
 * @config: loaded configuration.
 * @logger: optional logger for state transitions.
 * @error: optional error context.
 *
 * Probes are started only for reverse_proxy handlers that configure
 * health_uri. Probe results feed the same passive health state used by
 * upstream selection.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_http_proxy_start_health(const janus_config_t *config, janus_logger_t *logger,
                                  janus_error_t *error);

/**
 * janus_http_proxy_stop_health - Stop active health checks and free targets.
 */
void janus_http_proxy_stop_health(void);

/**
 * janus_http_proxy_shutdown - Close idle upstream connections and health state.
 *
 * Call after all worker threads have stopped using the proxy.
 */
void janus_http_proxy_shutdown(void);

#endif /* JANUS_HTTP_PROXY_H */
