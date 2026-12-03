/*
 * worker_conn.h - One accepted downstream connection owned by a worker loop.
 *
 * The object performs the TLS handshake and h2c preface detection without
 * blocking, then delegates to the HTTP/1.1 or HTTP/2 async connection. The
 * worker polls the socket entries returned by janus_worker_conn_poll().
 */
#ifndef JANUS_SERVER_WORKER_CONN_H
#define JANUS_SERVER_WORKER_CONN_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/config/config.h"
#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"
#include "janus/platform/tls.h"

typedef struct janus_worker_conn janus_worker_conn_t;

typedef struct janus_worker_conn_options {
    const janus_server_config_t *server;
    const janus_router_t *router;
    janus_tls_context_t *tls;
    janus_logger_t *logger;
    const janus_http_limits_t *limits;
    uint32_t client_idle_ms;
} janus_worker_conn_options_t;

janus_worker_conn_t *janus_worker_conn_create(janus_socket_t fd, const char *peer,
                                              const janus_worker_conn_options_t *options,
                                              janus_error_t *error);
void janus_worker_conn_destroy(janus_worker_conn_t *conn);
size_t janus_worker_conn_poll(janus_worker_conn_t *conn, janus_poll_entry_t *entries,
                              size_t capacity);
int janus_worker_conn_step(janus_worker_conn_t *conn, const janus_poll_entry_t *entries,
                           size_t count, janus_error_t *error);
bool janus_worker_conn_finished(const janus_worker_conn_t *conn);
void janus_worker_conn_set_drain(janus_worker_conn_t *conn, bool drain);
janus_socket_t janus_worker_conn_fd(const janus_worker_conn_t *conn);
size_t janus_worker_conn_bytes_read(const janus_worker_conn_t *conn);
size_t janus_worker_conn_bytes_written(const janus_worker_conn_t *conn);

#endif /* JANUS_SERVER_WORKER_CONN_H */
