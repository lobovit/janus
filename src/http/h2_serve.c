#include "janus/http/h2_serve.h"

#include <errno.h>
#include <limits.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/h2_conn.h"
#include "janus/http/h2_dispatch.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"

#define JANUS_H2_SERVE_MAX_OUTPUT (16u * 1024u * 1024u)
#define JANUS_H2_SERVE_MAX_PROXY_EVENTS 128u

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

int janus_h2_serve_prefix(const janus_router_t *router, janus_io_t *io, const char *peer,
                          janus_logger_t *logger, const janus_http_limits_t *limits,
                          const unsigned char *prefix, size_t prefix_length, janus_error_t *error) {
    janus_h2_connection_t connection;
    janus_h2_dispatch_t *dispatch;
    janus_h2_settings_t settings;
    janus_http_limits_t defaults;
    janus_deadline_t settings_deadline;
    janus_deadline_t idle_deadline;
    janus_buffer_t output;
    uint32_t settings_timeout_ms;
    uint32_t idle_timeout_ms;
    bool settings_armed = false;
    bool read_open = true;
    int result = 0;

    (void)peer;
    (void)logger;
    if (io == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 serve arguments");
        return -EINVAL;
    }
    janus_http_limits_defaults(&defaults);
    settings_timeout_ms =
        limits != NULL ? limits->h2_settings_timeout_ms : defaults.h2_settings_timeout_ms;
    idle_timeout_ms = limits != NULL ? limits->h2_idle_timeout_ms : defaults.h2_idle_timeout_ms;
    janus_deadline_clear(&settings_deadline);
    janus_deadline_clear(&idle_deadline);
    if (idle_timeout_ms != 0) {
        janus_deadline_set_ms(&idle_deadline, idle_timeout_ms);
    }
    if (janus_net_set_nonblocking(io->fd, true) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to make the HTTP/2 socket non-blocking");
        return -EIO;
    }

    janus_h2_settings_defaults(&settings);
    settings.has_max_concurrent_streams = true;
    settings.max_concurrent_streams = 100;
    settings.has_max_header_list_size = true;
    settings.max_header_list_size = 65536;
    if (janus_h2_connection_init(&connection, &settings) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to initialize HTTP/2 connection");
        return -ENOMEM;
    }
    dispatch = janus_h2_dispatch_create(router, &connection, limits, settings.max_header_list_size,
                                        settings.max_frame_size, error);
    if (dispatch == NULL) {
        janus_h2_connection_destroy(&connection);
        return -ENOMEM;
    }
    janus_h2_connection_set_stream_handler(&connection, janus_h2_dispatch_frame, dispatch);
    janus_h2_connection_set_reset_handler(&connection, janus_h2_dispatch_reset, dispatch);
    if (janus_buffer_init(&output, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to allocate HTTP/2 output");
        janus_h2_connection_destroy(&connection);
        janus_h2_dispatch_destroy(dispatch);
        return -ENOMEM;
    }

    if (prefix_length != 0) {
        if (prefix == NULL ||
            janus_h2_connection_feed(&connection, prefix, prefix_length, &output, error) != 0) {
            result = -EINVAL;
            goto cleanup;
        }
        {
            bool would_block = false;
            bool progress = false;

            result = janus_h2_serve_flush(io, &output, &would_block, &progress, error);
            if (result != 0) {
                goto cleanup;
            }
        }
    }

    while (connection.state != JANUS_H2_CONN_CLOSED && connection.state != JANUS_H2_CONN_ERROR &&
           (read_open || janus_buffer_length(&output) != 0)) {
        janus_poll_entry_t entries[JANUS_H2_SERVE_MAX_PROXY_EVENTS + 1u];
        janus_h2_dispatch_proxy_event_t proxy_events[JANUS_H2_SERVE_MAX_PROXY_EVENTS];
        size_t proxy_count;
        size_t entry_count;
        size_t index;
        janus_error_t poll_error;
        bool wrote = false;
        int polled;
        int timeout_ms;

        proxy_count = janus_h2_dispatch_proxy_count(dispatch);
        if (proxy_count > JANUS_H2_SERVE_MAX_PROXY_EVENTS) {
            proxy_count = JANUS_H2_SERVE_MAX_PROXY_EVENTS;
        }
        if (connection.settings_acked && settings_armed) {
            janus_deadline_clear(&settings_deadline);
            settings_armed = false;
        }
        if (!settings_armed && !connection.settings_acked &&
            connection.state != JANUS_H2_CONN_PREFACE && settings_timeout_ms != 0) {
            janus_deadline_set_ms(&settings_deadline, settings_timeout_ms);
            settings_armed = true;
        }
        if (settings_armed && janus_deadline_expired(&settings_deadline)) {
            result = janus_h2_goaway_encode(&output, connection.last_stream_id,
                                            JANUS_H2_ERROR_SETTINGS_TIMEOUT, NULL, 0);
            if (result == 0) {
                bool would_block = false;

                connection.state = JANUS_H2_CONN_CLOSED;
                result = janus_h2_serve_flush(io, &output, &would_block, NULL, error);
            }
            break;
        }
        if (proxy_count == 0 && idle_deadline.active && janus_deadline_expired(&idle_deadline)) {
            break;
        }

        entries[0] = (janus_poll_entry_t){0};
        entries[0].fd = io->fd;
        entries[0].want_read = read_open;
        entries[0].want_write = janus_buffer_length(&output) != 0;
        entry_count = 1;
        if (proxy_count != 0) {
            size_t event_count = janus_h2_dispatch_proxy_events(dispatch, proxy_events,
                                                                JANUS_H2_SERVE_MAX_PROXY_EVENTS);

            for (index = 0; index < event_count; index++) {
                entries[entry_count] = (janus_poll_entry_t){0};
                entries[entry_count].fd = proxy_events[index].fd;
                entries[entry_count].want_read = proxy_events[index].want_read;
                entries[entry_count].want_write = proxy_events[index].want_write;
                entry_count++;
            }
            proxy_count = entry_count - 1u;
        }
        timeout_ms =
            janus_h2_serve_wait_timeout(settings_armed ? &settings_deadline : NULL, &idle_deadline);
        janus_error_clear(&poll_error);
        polled = janus_poll_wait(entries, entry_count, timeout_ms, &poll_error);
        if (polled < 0) {
            JANUS_ERROR_SET(error, polled, "HTTP/2 poll failed: %s", poll_error.message);
            result = polled;
            break;
        }
        if (polled == 0) {
            continue;
        }
        if (entries[0].error && !entries[0].readable) {
            read_open = false;
        }

        if (read_open && entries[0].readable) {
            for (;;) {
                unsigned char scratch[4096];
                size_t bytes_read = 0;

                result = janus_io_read(io, scratch, sizeof(scratch), &bytes_read);
                if (result == -EAGAIN || result == -ETIMEDOUT) {
                    result = 0;
                    break;
                }
                if (result != 0) {
                    JANUS_ERROR_SET(error, result, "HTTP/2 read failed");
                    break;
                }
                if (bytes_read == 0) {
                    read_open = false;
                    break;
                }
                if (idle_timeout_ms != 0) {
                    janus_deadline_set_ms(&idle_deadline, idle_timeout_ms);
                }
                result = janus_h2_connection_feed(&connection, scratch, bytes_read, &output, error);
                if (result == 0) {
                    result = janus_h2_dispatch_flush(dispatch, &output, error);
                }
                if (result != 0) {
                    break;
                }
            }
        }
        if (result != 0) {
            break;
        }

        for (index = 0; index < proxy_count; index++) {
            if (!entries[index + 1u].readable && !entries[index + 1u].writable &&
                !entries[index + 1u].error) {
                continue;
            }
            if (proxy_events[index].session != NULL) {
                result = janus_h2_dispatch_proxy_session_step(
                    dispatch, proxy_events[index].session, entries[index + 1u].readable,
                    entries[index + 1u].writable || entries[index + 1u].error, &output, error);
            } else {
                result = janus_h2_dispatch_proxy_step(
                    dispatch, proxy_events[index].stream_id, entries[index + 1u].readable,
                    entries[index + 1u].writable || entries[index + 1u].error, &output, error);
            }
            if (result != 0) {
                break;
            }
            if (idle_timeout_ms != 0) {
                janus_deadline_set_ms(&idle_deadline, idle_timeout_ms);
            }
        }
        if (result != 0) {
            break;
        }

        if (janus_buffer_length(&output) != 0 || entries[0].writable) {
            bool would_block = false;

            result = janus_h2_serve_flush(io, &output, &would_block, &wrote, error);
            if (result != 0) {
                break;
            }
        }
        if (wrote && idle_timeout_ms != 0) {
            janus_deadline_set_ms(&idle_deadline, idle_timeout_ms);
        }
        if (janus_buffer_length(&output) > JANUS_H2_SERVE_MAX_OUTPUT) {
            JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 output queue exceeded its limit");
            result = -E2BIG;
            break;
        }
    }

cleanup:
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    janus_h2_dispatch_destroy(dispatch);
    return result;
}

int janus_h2_serve(const janus_router_t *router, janus_io_t *io, const char *peer,
                   janus_logger_t *logger, const janus_http_limits_t *limits,
                   janus_error_t *error) {
    return janus_h2_serve_prefix(router, io, peer, logger, limits, NULL, 0, error);
}
