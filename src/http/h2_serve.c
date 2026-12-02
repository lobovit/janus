#include "janus/http/h2_serve.h"

#include <errno.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/h2_conn.h"
#include "janus/http/h2_dispatch.h"
#include "janus/platform/net.h"

static int janus_h2_serve_flush(janus_io_t *io, janus_buffer_t *output, janus_error_t *error) {
    const unsigned char *data = janus_buffer_const_data(output);
    size_t length = janus_buffer_length(output);
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(io, data + offset, length - offset, &written);

        if (result == 0 && written != 0) {
            offset += written;
            continue;
        }
        if (result == 0) {
            JANUS_ERROR_SET(error, -EIO, "HTTP/2 write made no progress");
            return -EIO;
        }
        JANUS_ERROR_SET(error, result, "HTTP/2 write failed");
        return result;
    }
    janus_buffer_clear(output);
    return 0;
}

int janus_h2_serve_prefix(const janus_router_t *router, janus_io_t *io, const char *peer,
                          janus_logger_t *logger, const janus_http_limits_t *limits,
                          const unsigned char *prefix, size_t prefix_length, janus_error_t *error) {
    janus_h2_connection_t connection;
    janus_h2_dispatch_t *dispatch;
    janus_h2_settings_t settings;
    janus_buffer_t output;
    janus_deadline_t settings_deadline;
    uint32_t settings_timeout_ms;
    uint32_t original_recv_timeout = 0;
    bool timeout_saved = false;
    bool deadline_armed = false;
    int result = 0;

    (void)peer;
    (void)logger;
    if (io == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 serve arguments");
        return -EINVAL;
    }
    janus_deadline_clear(&settings_deadline);
    if (limits != NULL) {
        settings_timeout_ms = limits->h2_settings_timeout_ms;
    } else {
        janus_http_limits_t defaults;

        janus_http_limits_defaults(&defaults);
        settings_timeout_ms = defaults.h2_settings_timeout_ms;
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
        if (janus_buffer_length(&output) != 0) {
            result = janus_h2_serve_flush(io, &output, error);
            if (result != 0) {
                goto cleanup;
            }
        }
    }

    while (connection.state != JANUS_H2_CONN_CLOSED && connection.state != JANUS_H2_CONN_ERROR) {
        unsigned char scratch[4096];
        size_t bytes_read = 0;

        if (connection.settings_acked && deadline_armed) {
            janus_deadline_clear(&settings_deadline);
            deadline_armed = false;
            if (timeout_saved) {
                (void)janus_net_set_recv_timeout(io->fd, original_recv_timeout);
            }
        }
        if (!deadline_armed && !connection.settings_acked &&
            connection.state != JANUS_H2_CONN_PREFACE && settings_timeout_ms != 0) {
            janus_deadline_set_ms(&settings_deadline, settings_timeout_ms);
            deadline_armed = true;
            if (!timeout_saved && janus_net_get_recv_timeout(io->fd, &original_recv_timeout) == 0) {
                timeout_saved = true;
            }
        }
        if (deadline_armed && !connection.settings_acked) {
            int64_t remaining = janus_deadline_remaining_ms(&settings_deadline);

            if (remaining <= 0) {
                result = janus_h2_goaway_encode(&output, connection.last_stream_id,
                                                JANUS_H2_ERROR_SETTINGS_TIMEOUT, NULL, 0);
                if (result == 0) {
                    connection.state = JANUS_H2_CONN_CLOSED;
                    result = janus_h2_serve_flush(io, &output, error);
                }
                break;
            }
            if (timeout_saved) {
                uint32_t wait_ms = (uint32_t)remaining;

                if (original_recv_timeout != 0 && original_recv_timeout < wait_ms) {
                    wait_ms = original_recv_timeout;
                }
                (void)janus_net_set_recv_timeout(io->fd, wait_ms);
            }
        }

        result = janus_io_read(io, scratch, sizeof(scratch), &bytes_read);
        if (result != 0) {
            if (result == -EAGAIN || result == -ETIMEDOUT) {
                result = 0;
                if (deadline_armed && !connection.settings_acked) {
                    continue;
                }
            } else {
                JANUS_ERROR_SET(error, result, "HTTP/2 read failed");
            }
            break;
        }
        if (bytes_read == 0) {
            break;
        }
        result = janus_h2_connection_feed(&connection, scratch, bytes_read, &output, error);
        if (result == 0) {
            result = janus_h2_dispatch_flush(dispatch, &output, error);
        }
        if (janus_buffer_length(&output) != 0) {
            int flush_result = janus_h2_serve_flush(io, &output, error);

            if (flush_result != 0) {
                result = flush_result;
                break;
            }
        }
        if (result != 0) {
            break;
        }
    }

cleanup:
    if (timeout_saved) {
        (void)janus_net_set_recv_timeout(io->fd, original_recv_timeout);
    }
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
