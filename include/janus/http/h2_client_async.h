/*
 * h2_client_async.h - Non-blocking multiplexed HTTP/2 upstream client.
 *
 * Sessions own a single connection and carry many concurrent streams. A session
 * is created per calling thread (worker) through janus_h2_async_context_get();
 * each context keeps its own idle-session pool so no locks are needed on the
 * data path. The caller drives the session with readiness flags from the poll
 * loop and drives each stream through the same session.
 */
#ifndef JANUS_HTTP_H2_CLIENT_ASYNC_H
#define JANUS_HTTP_H2_CLIENT_ASYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/config/config.h"
#include "janus/core/error.h"
#include "janus/core/mem_pool.h"
#include "janus/http/headers.h"
#include "janus/http/request.h"
#include "janus/platform/net.h"

typedef struct janus_h2_async_context janus_h2_async_context_t;
typedef struct janus_h2_async_session janus_h2_async_session_t;
typedef struct janus_h2_async_stream janus_h2_async_stream_t;

/**
 * janus_h2_async_context_get - Return the per-thread session pool.
 *
 * The context is created lazily. Sessions in it are only touched by the owning
 * thread; janus_h2_async_shutdown() frees them after workers have stopped.
 */
janus_h2_async_context_t *janus_h2_async_context_get(void);

/**
 * janus_h2_async_session_acquire - Borrow a reusable idle session.
 *
 * Return: a session with spare stream capacity, or NULL when none is usable.
 */
janus_h2_async_session_t *janus_h2_async_session_acquire(janus_h2_async_context_t *context,
                                                         const janus_upstream_config_t *upstream);

/**
 * janus_h2_async_session_connect - Start a new cleartext (h2c) session.
 *
 * The connection is driven by janus_h2_async_session_step(). Use this only for
 * prior-knowledge h2c upstreams; TLS sessions are adopted after ALPN.
 */
janus_h2_async_session_t *janus_h2_async_session_connect(janus_h2_async_context_t *context,
                                                         const janus_upstream_config_t *upstream,
                                                         janus_error_t *error);

/**
 * janus_h2_async_session_adopt - Wrap an already connected, h2-negotiated IO.
 *
 * Takes ownership of @fd and @tls. The session sends the client preface and
 * SETTINGS before any queued request headers.
 */
janus_h2_async_session_t *janus_h2_async_session_adopt(janus_h2_async_context_t *context,
                                                       const janus_upstream_config_t *upstream,
                                                       janus_socket_t fd, void *tls,
                                                       janus_error_t *error);

int janus_h2_async_session_start_stream(janus_h2_async_session_t *session,
                                        const janus_http_request_t *request, const char *scheme,
                                        const unsigned char *body, size_t body_length,
                                        const janus_http_headers_t *trailers, janus_pool_t *pool,
                                        janus_h2_async_stream_t **stream_out, janus_error_t *error);

janus_socket_t janus_h2_async_session_fd(const janus_h2_async_session_t *session);
bool janus_h2_async_session_want_read(const janus_h2_async_session_t *session);
bool janus_h2_async_session_want_write(const janus_h2_async_session_t *session);
uint64_t janus_h2_async_session_generation(const janus_h2_async_session_t *session);
bool janus_h2_async_session_is_open(const janus_h2_async_session_t *session);
int janus_h2_async_session_step(janus_h2_async_session_t *session, bool readable, bool writable,
                                janus_error_t *error);

bool janus_h2_async_stream_headers_ready(const janus_h2_async_stream_t *stream);
bool janus_h2_async_stream_body_done(const janus_h2_async_stream_t *stream);
size_t janus_h2_async_stream_pending_body(const janus_h2_async_stream_t *stream);
size_t janus_h2_async_stream_body_bytes_sent(const janus_h2_async_stream_t *stream);
bool janus_h2_async_stream_done(const janus_h2_async_stream_t *stream);
bool janus_h2_async_stream_failed(const janus_h2_async_stream_t *stream, bool *retryable);
int janus_h2_async_stream_status(const janus_h2_async_stream_t *stream);
const janus_http_headers_t *janus_h2_async_stream_headers(const janus_h2_async_stream_t *stream);
const janus_http_headers_t *janus_h2_async_stream_trailers(const janus_h2_async_stream_t *stream);
int janus_h2_async_stream_read_body(janus_h2_async_stream_t *stream, void *buffer, size_t capacity,
                                    size_t *produced, bool *done, janus_error_t *error);
void janus_h2_async_session_release_stream(janus_h2_async_stream_t *stream);

/**
 * janus_h2_async_shutdown - Close all sessions owned by every worker context.
 */
void janus_h2_async_shutdown(void);

#endif /* JANUS_HTTP_H2_CLIENT_ASYNC_H */
