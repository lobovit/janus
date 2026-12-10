#include "janus/http/h2_serve.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/h2_conn.h"
#include "janus/http/h2_dispatch.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"

#define JANUS_H2_SERVE_MAX_OUTPUT (16u * 1024u * 1024u)
#define JANUS_H2_SERVE_MAX_PROXY_EVENTS 128u

struct janus_h2_serve_conn {
    janus_io_t *io;
    janus_h2_connection_t connection;
    janus_h2_dispatch_t *dispatch;
    janus_deadline_t settings_deadline;
    janus_deadline_t idle_deadline;
    janus_buffer_t output;
    janus_h2_dispatch_proxy_event_t proxy_events[JANUS_H2_SERVE_MAX_PROXY_EVENTS];
    size_t proxy_event_count;
    uint32_t settings_timeout_ms;
    uint32_t idle_timeout_ms;
    bool settings_armed;
    bool read_open;
    bool finished;
    bool draining;
};

static int janus_h2_serve_flush(janus_io_t *io, janus_buffer_t *output, bool *would_block,
                                bool *progress, janus_error_t *error) {
    const unsigned char *data;
    size_t length;

    *would_block = false;
    if (progress != NULL) {
        *progress = false;
    }
    for (;;) {
        size_t written = 0;
        int result;

        length = janus_buffer_length(output);
        if (length == 0) {
            return 0;
        }
        data = janus_buffer_const_data(output);
        result = janus_io_write(io, data, length, &written);
        if (result == 0 && written != 0) {
            janus_buffer_consume(output, written);
            if (progress != NULL) {
                *progress = true;
            }
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            *would_block = true;
            return 0;
        }
        JANUS_ERROR_SET(error, result != 0 ? result : -EIO, "HTTP/2 write failed");
        return result != 0 ? result : -EIO;
    }
}

static int janus_h2_serve_wait_timeout(const janus_deadline_t *settings,
                                       const janus_deadline_t *idle) {
    int64_t timeout = -1;

    if (settings != NULL && settings->active) {
        int64_t remaining = janus_deadline_remaining_ms(settings);

        if (remaining < 0) {
            remaining = 0;
        }
        timeout = remaining;
    }
    if (idle != NULL && idle->active) {
        int64_t remaining = janus_deadline_remaining_ms(idle);

        if (remaining < 0) {
            remaining = 0;
        }
        if (timeout < 0 || remaining < timeout) {
            timeout = remaining;
        }
    }
    if (timeout < 0) {
        return -1;
    }
    return timeout > (int64_t)INT_MAX ? INT_MAX : (int)timeout;
}

static void janus_h2_serve_arm_settings(janus_h2_serve_conn_t *conn) {
    if (conn->connection.settings_acked && conn->settings_armed) {
        janus_deadline_clear(&conn->settings_deadline);
        conn->settings_armed = false;
    }
    if (!conn->settings_armed && !conn->connection.settings_acked &&
        conn->connection.state != JANUS_H2_CONN_PREFACE && conn->settings_timeout_ms != 0) {
        janus_deadline_set_ms(&conn->settings_deadline, conn->settings_timeout_ms);
        conn->settings_armed = true;
    }
}

janus_h2_serve_conn_t *janus_h2_serve_conn_create(const janus_router_t *router, janus_io_t *io,
                                                  const char *peer, janus_logger_t *logger,
                                                  const janus_http_limits_t *limits,
                                                  const unsigned char *prefix, size_t prefix_length,
                                                  janus_error_t *error) {
    janus_h2_serve_conn_t *conn;
    janus_h2_settings_t settings;
    janus_http_limits_t defaults;

    (void)peer;
    (void)logger;
    if (io == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 serve arguments");
        return NULL;
    }
    conn = (janus_h2_serve_conn_t *)calloc(1, sizeof(*conn));
    if (conn == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 serve state");
        return NULL;
    }
    conn->io = io;
    janus_http_limits_defaults(&defaults);
    conn->settings_timeout_ms =
        limits != NULL ? limits->h2_settings_timeout_ms : defaults.h2_settings_timeout_ms;
    conn->idle_timeout_ms =
        limits != NULL ? limits->h2_idle_timeout_ms : defaults.h2_idle_timeout_ms;
    janus_deadline_clear(&conn->settings_deadline);
    janus_deadline_clear(&conn->idle_deadline);
    if (conn->idle_timeout_ms != 0) {
        janus_deadline_set_ms(&conn->idle_deadline, conn->idle_timeout_ms);
    }
    if (janus_net_set_nonblocking(io->fd, true) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to make the HTTP/2 socket non-blocking");
        free(conn);
        return NULL;
    }
    janus_h2_settings_defaults(&settings);
    settings.has_max_concurrent_streams = true;
    settings.max_concurrent_streams = 100;
    settings.has_max_header_list_size = true;
    settings.max_header_list_size = 65536;
    if (janus_h2_connection_init(&conn->connection, &settings) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to initialize HTTP/2 connection");
        free(conn);
        return NULL;
    }
    conn->dispatch =
        janus_h2_dispatch_create(router, &conn->connection, limits, settings.max_header_list_size,
                                 settings.max_frame_size, error);
    if (conn->dispatch == NULL) {
        janus_h2_connection_destroy(&conn->connection);
        free(conn);
        return NULL;
    }
    janus_h2_dispatch_set_transport(conn->dispatch, io, false);
    janus_h2_connection_set_stream_handler(&conn->connection, janus_h2_dispatch_frame,
                                           conn->dispatch);
    janus_h2_connection_set_reset_handler(&conn->connection, janus_h2_dispatch_reset,
                                          conn->dispatch);
    if (janus_buffer_init(&conn->output, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to allocate HTTP/2 output");
        janus_h2_dispatch_destroy(conn->dispatch);
        janus_h2_connection_destroy(&conn->connection);
        free(conn);
        return NULL;
    }
    conn->read_open = true;
    if (prefix_length != 0) {
        bool would_block = false;

        if (prefix == NULL ||
            janus_h2_connection_feed(&conn->connection, prefix, prefix_length, &conn->output,
                                     error) != 0 ||
            janus_h2_serve_flush(io, &conn->output, &would_block, NULL, error) != 0) {
            janus_h2_serve_conn_destroy(conn);
            return NULL;
        }
    }
    return conn;
}

void janus_h2_serve_conn_set_strict_sni(janus_h2_serve_conn_t *conn, bool strict_sni) {
    if (conn == NULL) {
        return;
    }
    janus_h2_dispatch_set_transport(conn->dispatch, conn->io, strict_sni);
}

void janus_h2_serve_conn_destroy(janus_h2_serve_conn_t *conn) {
    if (conn == NULL) {
        return;
    }
    janus_buffer_free(&conn->output);
    janus_h2_connection_destroy(&conn->connection);
    janus_h2_dispatch_destroy(conn->dispatch);
    free(conn);
}

size_t janus_h2_serve_conn_poll(janus_h2_serve_conn_t *conn, janus_poll_entry_t *entries,
                                size_t capacity) {
    size_t index;
    size_t count = 1;

    if (conn == NULL || entries == NULL || capacity == 0 || conn->finished) {
        return 0;
    }
    janus_h2_serve_arm_settings(conn);
    conn->proxy_event_count = janus_h2_dispatch_proxy_events(conn->dispatch, conn->proxy_events,
                                                             JANUS_H2_SERVE_MAX_PROXY_EVENTS);
    entries[0] = (janus_poll_entry_t){0};
    entries[0].fd = conn->io->fd;
    entries[0].want_read = conn->read_open && (!conn->draining || conn->proxy_event_count != 0);
    entries[0].want_write = janus_buffer_length(&conn->output) != 0;
    for (index = 0; index < conn->proxy_event_count && count < capacity; index++) {
        entries[count] = (janus_poll_entry_t){0};
        entries[count].fd = conn->proxy_events[index].fd;
        entries[count].want_read = conn->proxy_events[index].want_read;
        entries[count].want_write = conn->proxy_events[index].want_write;
        count++;
    }
    return count;
}

int janus_h2_serve_conn_step(janus_h2_serve_conn_t *conn, const janus_poll_entry_t *entries,
                             size_t count, janus_error_t *error) {
    size_t index;
    size_t proxy_count;
    int result = 0;
    bool wrote = false;

    if (conn == NULL || entries == NULL || count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 step arguments");
        return -EINVAL;
    }
    if (conn->finished) {
        return 0;
    }
    proxy_count = conn->proxy_event_count;
    janus_h2_serve_arm_settings(conn);
    if (conn->settings_armed && janus_deadline_expired(&conn->settings_deadline)) {
        bool would_block = false;

        result = janus_h2_goaway_encode(&conn->output, conn->connection.last_stream_id,
                                        JANUS_H2_ERROR_SETTINGS_TIMEOUT, NULL, 0);
        if (result != 0) {
            conn->finished = true;
            return result;
        }
        conn->connection.state = JANUS_H2_CONN_CLOSED;
        result = janus_h2_serve_flush(conn->io, &conn->output, &would_block, NULL, error);
        conn->finished = true;
        return result;
    }
    result = janus_h2_dispatch_tick(conn->dispatch, &conn->output, error);
    if (result != 0) {
        conn->finished = true;
        return result;
    }
    if (proxy_count == 0 && conn->idle_deadline.active &&
        janus_deadline_expired(&conn->idle_deadline)) {
        conn->finished = true;
        return 0;
    }
    if (conn->draining && proxy_count == 0 && janus_buffer_length(&conn->output) == 0) {
        conn->finished = true;
        return 0;
    }
    if (entries[0].error && !entries[0].readable) {
        conn->read_open = false;
    }
    if (conn->read_open && entries[0].readable) {
        for (;;) {
            unsigned char scratch[4096];
            size_t bytes_read = 0;

            result = janus_io_read(conn->io, scratch, sizeof(scratch), &bytes_read);
            if (result == -EAGAIN || result == -ETIMEDOUT) {
                result = 0;
                break;
            }
            if (result != 0) {
                JANUS_ERROR_SET(error, result, "HTTP/2 read failed");
                break;
            }
            if (bytes_read == 0) {
                conn->read_open = false;
                break;
            }
            if (conn->idle_timeout_ms != 0) {
                janus_deadline_set_ms(&conn->idle_deadline, conn->idle_timeout_ms);
            }
            result = janus_h2_connection_feed(&conn->connection, scratch, bytes_read, &conn->output,
                                              error);
            if (result == 0) {
                result = janus_h2_dispatch_flush(conn->dispatch, &conn->output, error);
            }
            if (result != 0) {
                break;
            }
        }
    }
    if (result != 0) {
        conn->finished = true;
        return result;
    }
    for (index = 0; index < proxy_count && index + 1u < count; index++) {
        if (!entries[index + 1u].readable && !entries[index + 1u].writable &&
            !entries[index + 1u].error) {
            continue;
        }
        if (conn->proxy_events[index].session != NULL) {
            result = janus_h2_dispatch_proxy_session_step(
                conn->dispatch, conn->proxy_events[index].session, entries[index + 1u].readable,
                entries[index + 1u].writable || entries[index + 1u].error, &conn->output, error);
        } else {
            result = janus_h2_dispatch_proxy_step(
                conn->dispatch, conn->proxy_events[index].stream_id, entries[index + 1u].readable,
                entries[index + 1u].writable || entries[index + 1u].error, &conn->output, error);
        }
        if (result != 0) {
            conn->finished = true;
            return result;
        }
        if (conn->idle_timeout_ms != 0) {
            janus_deadline_set_ms(&conn->idle_deadline, conn->idle_timeout_ms);
        }
    }
    janus_h2_dispatch_cleanup(conn->dispatch);
    if (janus_buffer_length(&conn->output) != 0 || entries[0].writable) {
        bool would_block = false;

        result = janus_h2_serve_flush(conn->io, &conn->output, &would_block, &wrote, error);
        if (result != 0) {
            conn->finished = true;
            return result;
        }
    }
    if (wrote && conn->idle_timeout_ms != 0) {
        janus_deadline_set_ms(&conn->idle_deadline, conn->idle_timeout_ms);
    }
    if (janus_buffer_length(&conn->output) > JANUS_H2_SERVE_MAX_OUTPUT) {
        JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 output queue exceeded its limit");
        conn->finished = true;
        return -E2BIG;
    }
    if (conn->connection.state == JANUS_H2_CONN_CLOSED ||
        conn->connection.state == JANUS_H2_CONN_ERROR) {
        if (janus_buffer_length(&conn->output) == 0) {
            conn->finished = true;
        }
    }
    if (conn->draining && conn->proxy_event_count == 0 && janus_buffer_length(&conn->output) == 0) {
        conn->finished = true;
    }
    return 0;
}

int janus_h2_serve_conn_timeout(const janus_h2_serve_conn_t *conn) {
    if (conn == NULL) {
        return -1;
    }
    return janus_h2_serve_wait_timeout(conn->settings_armed ? &conn->settings_deadline : NULL,
                                       &conn->idle_deadline);
}

bool janus_h2_serve_conn_finished(const janus_h2_serve_conn_t *conn) {
    return conn == NULL || conn->finished;
}

void janus_h2_serve_conn_set_drain(janus_h2_serve_conn_t *conn, bool drain) {
    if (conn != NULL) {
        conn->draining = drain;
    }
}

int janus_h2_serve_prefix(const janus_router_t *router, janus_io_t *io, const char *peer,
                          janus_logger_t *logger, const janus_http_limits_t *limits,
                          const unsigned char *prefix, size_t prefix_length, janus_error_t *error) {
    janus_h2_serve_conn_t *conn;
    int result = 0;

    conn =
        janus_h2_serve_conn_create(router, io, peer, logger, limits, prefix, prefix_length, error);
    if (conn == NULL) {
        return -1;
    }
    while (!janus_h2_serve_conn_finished(conn)) {
        janus_poll_entry_t entries[JANUS_H2_SERVE_MAX_PROXY_EVENTS + 1u];
        size_t entry_count =
            janus_h2_serve_conn_poll(conn, entries, JANUS_H2_SERVE_MAX_PROXY_EVENTS + 1u);
        janus_error_t poll_error;
        int timeout_ms;
        int polled;

        if (entry_count == 0) {
            break;
        }
        timeout_ms = janus_h2_serve_conn_timeout(conn);
        janus_error_clear(&poll_error);
        polled = janus_poll_wait(entries, entry_count, timeout_ms, &poll_error);
        if (polled < 0) {
            JANUS_ERROR_SET(error, polled, "HTTP/2 poll failed: %s", poll_error.message);
            result = polled;
            break;
        }
        result = janus_h2_serve_conn_step(conn, entries, entry_count, error);
        if (result != 0) {
            break;
        }
    }
    janus_h2_serve_conn_destroy(conn);
    return result;
}

int janus_h2_serve(const janus_router_t *router, janus_io_t *io, const char *peer,
                   janus_logger_t *logger, const janus_http_limits_t *limits,
                   janus_error_t *error) {
    return janus_h2_serve_prefix(router, io, peer, logger, limits, NULL, 0, error);
}
