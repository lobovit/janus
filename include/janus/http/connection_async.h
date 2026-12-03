/*
 * connection_async.h - Non-blocking HTTP/1.x downstream connection.
 *
 * The worker owns the poll loop. This object exposes its downstream socket and,
 * while proxying, its upstream socket as poll entries, and advances one or more
 * steps per readiness event without blocking. Request bodies remain buffered so
 * they can be replayed by the async proxy.
 */
#ifndef JANUS_HTTP_CONNECTION_ASYNC_H
#define JANUS_HTTP_CONNECTION_ASYNC_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/config/config.h"
#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
#include "janus/platform/poll.h"

typedef struct janus_http_conn_async janus_http_conn_async_t;

janus_http_conn_async_t *janus_http_conn_async_create(const janus_server_config_t *server,
                                                      const janus_router_t *router, janus_io_t *io,
                                                      const char *peer, janus_logger_t *logger,
                                                      const janus_http_limits_t *limits,
                                                      uint32_t idle_timeout_ms,
                                                      const unsigned char *prefix,
                                                      size_t prefix_length, janus_error_t *error);
void janus_http_conn_async_destroy(janus_http_conn_async_t *conn);
size_t janus_http_conn_async_poll(janus_http_conn_async_t *conn, janus_poll_entry_t *entries,
                                  size_t capacity);
int janus_http_conn_async_step(janus_http_conn_async_t *conn, const janus_poll_entry_t *entries,
                               size_t count, janus_error_t *error);
bool janus_http_conn_async_finished(const janus_http_conn_async_t *conn);
void janus_http_conn_async_set_drain(janus_http_conn_async_t *conn, bool drain);

#endif /* JANUS_HTTP_CONNECTION_ASYNC_H */
