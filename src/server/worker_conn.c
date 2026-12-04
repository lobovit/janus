#include "janus/server/worker_conn.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/connection_async.h"
#include "janus/http/h2.h"
#include "janus/http/h2_serve.h"
#include "janus/platform/io.h"

typedef enum janus_worker_conn_state {
    JANUS_WORKER_CONN_TLS = 0,
    JANUS_WORKER_CONN_SNIFF,
    JANUS_WORKER_CONN_HTTP1,
    JANUS_WORKER_CONN_HTTP2,
} janus_worker_conn_state_t;

struct janus_worker_conn {
    janus_worker_conn_options_t options;
    janus_io_t io;
    janus_socket_t fd;
    char peer[64];
    janus_worker_conn_state_t state;
    janus_tls_connection_t *tls_connection;
    bool tls_want_write;
    unsigned char prefix[JANUS_H2_PREFACE_LEN];
    size_t prefix_len;
    janus_http_conn_async_t *http1;
    janus_h2_serve_conn_t *http2;
    bool finished;
    bool drain;
    uint64_t last_activity_ns;
};

static bool janus_worker_conn_idle_expired(const janus_worker_conn_t *conn) {
    if (conn->options.client_idle_ms == 0) {
        return false;
    }
    return janus_monotonic_ns() - conn->last_activity_ns >
           ((uint64_t)conn->options.client_idle_ms * 1000000ULL);
}

janus_worker_conn_t *janus_worker_conn_create(janus_socket_t fd, const char *peer,
                                              const janus_worker_conn_options_t *options,
                                              janus_error_t *error) {
    janus_worker_conn_t *conn;

    if (options == NULL || options->server == NULL || options->router == NULL ||
        !janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid worker connection arguments");
        return NULL;
    }
    conn = (janus_worker_conn_t *)calloc(1, sizeof(*conn));
    if (conn == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating worker connection");
        return NULL;
    }
    conn->options = *options;
    conn->fd = fd;
    if (peer != NULL) {
        (void)snprintf(conn->peer, sizeof(conn->peer), "%s", peer);
    }
    janus_io_init(&conn->io, fd);
    (void)janus_net_set_nonblocking(fd, true);
    (void)janus_net_set_nodelay(fd, true);
    conn->last_activity_ns = janus_monotonic_ns();
#if defined(JANUS_TLS)
    if (options->tls != NULL) {
        if (janus_tls_accept_start(options->tls, fd, &conn->tls_connection, error) != 0) {
            free(conn);
            return NULL;
        }
        conn->state = JANUS_WORKER_CONN_TLS;
        return conn;
    }
#else
    if (options->tls != NULL) {
        JANUS_ERROR_SET(error, -ENOTSUP, "TLS requires a build with TLS=1");
        free(conn);
        return NULL;
    }
#endif
    conn->state = JANUS_WORKER_CONN_SNIFF;
    return conn;
}

void janus_worker_conn_destroy(janus_worker_conn_t *conn) {
    if (conn == NULL) {
        return;
    }
    if (conn->http1 != NULL) {
        janus_http_conn_async_destroy(conn->http1);
    }
    if (conn->http2 != NULL) {
        janus_h2_serve_conn_destroy(conn->http2);
    }
#if defined(JANUS_TLS)
    if (conn->tls_connection != NULL) {
        janus_tls_connection_destroy(conn->tls_connection);
    }
#endif
    free(conn);
}

size_t janus_worker_conn_poll(janus_worker_conn_t *conn, janus_poll_entry_t *entries,
                              size_t capacity) {
    if (conn == NULL || entries == NULL || capacity == 0 || conn->finished) {
        return 0;
    }
    switch (conn->state) {
        case JANUS_WORKER_CONN_TLS:
            entries[0] = (janus_poll_entry_t){0};
            entries[0].fd = conn->fd;
            entries[0].want_read = true;
            entries[0].want_write = conn->tls_want_write;
            return 1;
        case JANUS_WORKER_CONN_SNIFF:
            entries[0] = (janus_poll_entry_t){0};
            entries[0].fd = conn->fd;
            entries[0].want_read = true;
            return 1;
        case JANUS_WORKER_CONN_HTTP1:
            return janus_http_conn_async_poll(conn->http1, entries, capacity);
        case JANUS_WORKER_CONN_HTTP2:
            return janus_h2_serve_conn_poll(conn->http2, entries, capacity);
        default:
            return 0;
    }
}

static int janus_worker_conn_start_http(janus_worker_conn_t *conn, bool h2c, janus_error_t *error) {
    bool use_h2 = h2c;

#if defined(JANUS_TLS)
    if (conn->tls_connection != NULL) {
        const char *alpn = NULL;
        size_t alpn_len = 0;

        if (janus_tls_connection_selected_alpn(conn->tls_connection, &alpn, &alpn_len) == 0 &&
            alpn_len == 2 && memcmp(alpn, "h2", 2) == 0) {
            use_h2 = true;
        }
        janus_io_set_tls(&conn->io, conn->tls_connection);
    }
#endif
    if (use_h2) {
        conn->http2 = janus_h2_serve_conn_create(conn->options.router, &conn->io, conn->peer,
                                                 conn->options.logger, conn->options.limits,
                                                 conn->prefix, conn->prefix_len, error);
        if (conn->http2 == NULL) {
            return -EIO;
        }
        janus_h2_serve_conn_set_strict_sni(conn->http2, conn->options.server != NULL &&
                                                            conn->options.server->tls_client_auth !=
                                                                JANUS_TLS_CLIENT_AUTH_NONE);
        conn->state = JANUS_WORKER_CONN_HTTP2;
        return 0;
    }
    conn->http1 = janus_http_conn_async_create(
        conn->options.server, conn->options.router, &conn->io, conn->peer, conn->options.logger,
        conn->options.limits, conn->options.client_idle_ms, conn->prefix, conn->prefix_len, error);
    if (conn->http1 == NULL) {
        return -EIO;
    }
    conn->state = JANUS_WORKER_CONN_HTTP1;
    return 0;
}

int janus_worker_conn_step(janus_worker_conn_t *conn, const janus_poll_entry_t *entries,
                           size_t count, janus_error_t *error) {
    if (conn == NULL || entries == NULL || count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid worker connection step arguments");
        return -EINVAL;
    }
    if (conn->finished) {
        return 0;
    }
    if (conn->drain &&
        (conn->state == JANUS_WORKER_CONN_TLS || conn->state == JANUS_WORKER_CONN_SNIFF)) {
        conn->finished = true;
        return 0;
    }
    if (janus_worker_conn_idle_expired(conn)) {
        conn->finished = true;
        return 0;
    }
    switch (conn->state) {
        case JANUS_WORKER_CONN_TLS: {
#if defined(JANUS_TLS)
            bool done = false;
            bool want_write = false;
            int result =
                janus_tls_accept_handshake(conn->tls_connection, &done, &want_write, error);

            if (result != 0) {
                conn->finished = true;
                return result;
            }
            conn->tls_want_write = want_write;
            if (!done) {
                return 0;
            }
            conn->last_activity_ns = janus_monotonic_ns();
            result = janus_worker_conn_start_http(conn, false, error);
            if (result != 0) {
                conn->finished = true;
                return result;
            }
            return 0;
#else
            conn->finished = true;
            return -ENOTSUP;
#endif
        }
        case JANUS_WORKER_CONN_SNIFF: {
            unsigned char byte = 0;
            size_t bytes_read = 0;
            int result = janus_io_read(&conn->io, &byte, 1, &bytes_read);

            if (result == -EAGAIN || result == -ETIMEDOUT) {
                return 0;
            }
            if (result != 0) {
                conn->finished = true;
                return result;
            }
            if (bytes_read == 0) {
                conn->finished = true;
                return 0;
            }
            conn->last_activity_ns = janus_monotonic_ns();
            conn->prefix[conn->prefix_len++] = byte;
            if (conn->prefix[conn->prefix_len - 1u] !=
                (unsigned char)JANUS_H2_PREFACE[conn->prefix_len - 1u]) {
                result = janus_worker_conn_start_http(conn, false, error);
                if (result != 0) {
                    conn->finished = true;
                    return result;
                }
                return 0;
            }
            if (conn->prefix_len == JANUS_H2_PREFACE_LEN) {
                result = janus_worker_conn_start_http(conn, true, error);
                if (result != 0) {
                    conn->finished = true;
                    return result;
                }
            }
            return 0;
        }
        case JANUS_WORKER_CONN_HTTP1: {
            int result = janus_http_conn_async_step(conn->http1, entries, count, error);

            if (result != 0) {
                conn->finished = true;
                return result;
            }
            if (janus_http_conn_async_finished(conn->http1)) {
                conn->finished = true;
            }
            return 0;
        }
        case JANUS_WORKER_CONN_HTTP2: {
            int result = janus_h2_serve_conn_step(conn->http2, entries, count, error);

            if (result != 0) {
                conn->finished = true;
                return result;
            }
            if (janus_h2_serve_conn_finished(conn->http2)) {
                conn->finished = true;
            }
            return 0;
        }
        default:
            conn->finished = true;
            return 0;
    }
}

bool janus_worker_conn_finished(const janus_worker_conn_t *conn) {
    return conn == NULL || conn->finished;
}

void janus_worker_conn_set_drain(janus_worker_conn_t *conn, bool drain) {
    if (conn == NULL) {
        return;
    }
    conn->drain = drain;
    if (conn->http1 != NULL) {
        janus_http_conn_async_set_drain(conn->http1, drain);
    }
    if (conn->http2 != NULL) {
        janus_h2_serve_conn_set_drain(conn->http2, drain);
    }
}

janus_socket_t janus_worker_conn_fd(const janus_worker_conn_t *conn) {
    return conn != NULL ? conn->fd : JANUS_INVALID_SOCKET;
}

size_t janus_worker_conn_bytes_read(const janus_worker_conn_t *conn) {
    return conn != NULL ? (size_t)conn->io.bytes_read : 0;
}

size_t janus_worker_conn_bytes_written(const janus_worker_conn_t *conn) {
    return conn != NULL ? (size_t)conn->io.bytes_written : 0;
}
