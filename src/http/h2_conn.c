#include "janus/http/h2_conn.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define JANUS_H2_INITIAL_WINDOW 65535
#define JANUS_H2_MAX_FLOW_WINDOW 0x7fffffffu
#define JANUS_H2_MAX_CONTINUATIONS 16u
#define JANUS_H2_MAX_HEADER_BLOCK_BYTES (256u * 1024u)

static int janus_h2_connection_append_frame(janus_buffer_t *output, uint8_t type, uint8_t flags,
                                            uint32_t stream_id, const unsigned char *payload,
                                            size_t length) {
    janus_h2_frame_header_t header;
    unsigned char encoded[9];
    int result;

    if (length > 0xffffffu) {
        return -E2BIG;
    }
    header.length = (uint32_t)length;
    header.type = type;
    header.flags = flags;
    header.stream_id = stream_id;
    result = janus_h2_frame_header_encode(&header, encoded);
    if (result != 0) {
        return result;
    }
    result = janus_buffer_append(output, encoded, sizeof(encoded));
    if (result == 0 && length != 0) {
        result = janus_buffer_append(output, payload, length);
    }
    return result;
}

int janus_h2_connection_init(janus_h2_connection_t *connection,
                             const janus_h2_settings_t *local_settings) {
    if (connection == NULL) {
        return -EINVAL;
    }
    memset(connection, 0, sizeof(*connection));
    if (local_settings != NULL) {
        connection->local_settings = *local_settings;
    } else {
        janus_h2_settings_defaults(&connection->local_settings);
    }
    janus_h2_settings_defaults(&connection->peer_settings);
    connection->recv_window = JANUS_H2_INITIAL_WINDOW;
    connection->send_window = JANUS_H2_INITIAL_WINDOW;
    connection->state = JANUS_H2_CONN_PREFACE;
    if (janus_buffer_init(&connection->input, 4096) != 0) {
        return -ENOMEM;
    }
    return 0;
}

void janus_h2_connection_set_stream_handler(janus_h2_connection_t *connection,
                                            janus_h2_stream_handler_t handler, void *user) {
    if (connection == NULL) {
        return;
    }
    connection->stream_handler = handler;
    connection->stream_user = user;
}

void janus_h2_connection_set_reset_handler(janus_h2_connection_t *connection,
                                           janus_h2_reset_handler_t handler, void *user) {
    if (connection == NULL) {
        return;
    }
    connection->reset_handler = handler;
    connection->reset_user = user;
}

void janus_h2_connection_destroy(janus_h2_connection_t *connection) {
    size_t index;

    if (connection == NULL) {
        return;
    }
    janus_buffer_free(&connection->input);
    for (index = 0; index < connection->stream_count; index++) {
        free(connection->streams[index]);
    }
    free((void *)connection->streams);
    memset(connection, 0, sizeof(*connection));
}

static int janus_h2_connection_fail(janus_h2_connection_t *connection, janus_buffer_t *output,
                                    uint32_t error_code, int result, janus_error_t *error) {
    if (connection->state != JANUS_H2_CONN_ERROR && connection->state != JANUS_H2_CONN_CLOSED) {
        (void)janus_h2_goaway_encode(output, connection->last_stream_id, error_code, NULL, 0);
        connection->state = JANUS_H2_CONN_ERROR;
    }
    (void)error;
    return result;
}

static janus_h2_stream_t *janus_h2_connection_find_stream(janus_h2_connection_t *connection,
                                                          uint32_t stream_id) {
    size_t index;

    for (index = 0; index < connection->stream_count; index++) {
        if (connection->streams[index]->stream_id == stream_id) {
            return connection->streams[index];
        }
    }
    return NULL;
}

static size_t janus_h2_connection_find_stream_index(const janus_h2_connection_t *connection,
                                                    uint32_t stream_id) {
    size_t index;

    for (index = 0; index < connection->stream_count; index++) {
        if (connection->streams[index]->stream_id == stream_id) {
            return index;
        }
    }
    return SIZE_MAX;
}

static void janus_h2_connection_remove_stream(janus_h2_connection_t *connection, size_t index) {
    janus_h2_stream_t *stream = connection->streams[index];

    connection->stream_count--;
    if (index != connection->stream_count) {
        connection->streams[index] = connection->streams[connection->stream_count];
    }
    connection->streams[connection->stream_count] = NULL;
    free(stream);
}

static void janus_h2_stream_mark_remote_closed(janus_h2_stream_t *stream) {
    stream->remote_closed = true;
    stream->state =
        stream->local_closed ? JANUS_H2_STREAM_CLOSED : JANUS_H2_STREAM_HALF_CLOSED_REMOTE;
}

static void janus_h2_connection_remove_if_closed(janus_h2_connection_t *connection,
                                                 uint32_t stream_id) {
    size_t index = janus_h2_connection_find_stream_index(connection, stream_id);

    if (index != SIZE_MAX) {
        janus_h2_stream_t *stream = connection->streams[index];

        if (stream->local_closed && stream->remote_closed) {
            janus_h2_connection_remove_stream(connection, index);
        }
    }
}

static int janus_h2_connection_add_stream(janus_h2_connection_t *connection, uint32_t stream_id,
                                          janus_error_t *error) {
    janus_h2_stream_t **streams;
    janus_h2_stream_t *stream;
    size_t capacity;

    if (connection->stream_count == connection->stream_capacity) {
        capacity = connection->stream_capacity == 0 ? 8u : connection->stream_capacity * 2u;
        if (capacity < connection->stream_capacity ||
            capacity > SIZE_MAX / sizeof(*connection->streams)) {
            JANUS_ERROR_SET(error, -E2BIG, "too many HTTP/2 streams");
            return -E2BIG;
        }
        streams = (janus_h2_stream_t **)realloc((void *)connection->streams,
                                                capacity * sizeof(*connection->streams));
        if (streams == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory tracking HTTP/2 streams");
            return -ENOMEM;
        }
        connection->streams = streams;
        connection->stream_capacity = capacity;
    }
    stream = (janus_h2_stream_t *)calloc(1, sizeof(*stream));
    if (stream == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 stream");
        return -ENOMEM;
    }
    stream->stream_id = stream_id;
    stream->state = JANUS_H2_STREAM_OPEN;
    stream->recv_window = (int64_t)connection->local_settings.initial_window_size;
    stream->send_window = (int64_t)connection->peer_settings.initial_window_size;
    connection->streams[connection->stream_count++] = stream;
    return 0;
}

int janus_h2_connection_stream_close_local(janus_h2_connection_t *connection, uint32_t stream_id,
                                           bool *closed) {
    janus_h2_stream_t *stream;

    if (connection == NULL || closed == NULL || stream_id == 0) {
        return -EINVAL;
    }
    *closed = false;
    stream = janus_h2_connection_find_stream(connection, stream_id);
    if (stream == NULL) {
        *closed = true;
        return 0;
    }
    stream->local_closed = true;
    if (stream->remote_closed) {
        size_t index = janus_h2_connection_find_stream_index(connection, stream_id);

        stream->state = JANUS_H2_STREAM_CLOSED;
        if (index != SIZE_MAX) {
            janus_h2_connection_remove_stream(connection, index);
        }
        *closed = true;
        return 0;
    }
    stream->state = JANUS_H2_STREAM_HALF_CLOSED_LOCAL;
    return 0;
}

static int janus_h2_connection_send_rst(janus_buffer_t *output, uint32_t stream_id,
                                        uint32_t error_code, janus_error_t *error) {
    int result = janus_h2_rst_stream_encode(output, stream_id, error_code);

    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to send HTTP/2 RST_STREAM");
    }
    return result;
}

static int janus_h2_connection_handle_headers(janus_h2_connection_t *connection,
                                              const janus_h2_frame_header_t *header,
                                              const unsigned char *payload, janus_buffer_t *output,
                                              janus_error_t *error) {
    janus_h2_stream_t *stream;
    int result;

    if ((header->stream_id & 1u) == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "client opened an even HTTP/2 stream");
        return -EINVAL;
    }
    stream = janus_h2_connection_find_stream(connection, header->stream_id);
    if (stream == NULL) {
        if (header->stream_id <= connection->last_stream_id) {
            JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 stream id was already used");
            return -EINVAL;
        }
        if (connection->stream_count >= connection->local_settings.max_concurrent_streams) {
            uint32_t limit = connection->local_settings.max_concurrent_streams > 100u
                                 ? connection->local_settings.max_concurrent_streams
                                 : 100u;

            if (connection->refused_streams >= limit) {
                result = janus_h2_goaway_encode(output, connection->last_stream_id,
                                                JANUS_H2_ERROR_NO_ERROR, NULL, 0);
                if (result != 0) {
                    JANUS_ERROR_SET(error, result, "failed to send HTTP/2 GOAWAY");
                    return result;
                }
                connection->state = JANUS_H2_CONN_CLOSED;
                return 0;
            }
            connection->refused_streams++;
            return janus_h2_connection_send_rst(output, header->stream_id,
                                                JANUS_H2_ERROR_REFUSED_STREAM, error);
        }
        result = janus_h2_connection_add_stream(connection, header->stream_id, error);
        if (result != 0) {
            return result;
        }
        connection->last_stream_id = header->stream_id;
        stream = connection->streams[connection->stream_count - 1u];
    } else if (stream->state == JANUS_H2_STREAM_HALF_CLOSED_REMOTE) {
        return janus_h2_connection_send_rst(output, header->stream_id, JANUS_H2_ERROR_STREAM_CLOSED,
                                            error);
    }

    if ((header->flags & JANUS_H2_FLAG_END_HEADERS) == 0) {
        connection->continuation_active = true;
        connection->continuation_stream_id = header->stream_id;
        connection->continuation_count = 1;
        connection->continuation_bytes = header->length;
        if (connection->continuation_bytes > JANUS_H2_MAX_HEADER_BLOCK_BYTES) {
            return janus_h2_connection_fail(connection, output, JANUS_H2_ERROR_COMPRESSION_ERROR,
                                            -E2BIG, error);
        }
    } else {
        connection->continuation_active = false;
        connection->continuation_count = 0;
        connection->continuation_bytes = 0;
    }
    if ((header->flags & JANUS_H2_FLAG_END_STREAM) != 0) {
        janus_h2_stream_mark_remote_closed(stream);
    }
    if (connection->stream_handler == NULL) {
        JANUS_ERROR_SET(error, -ENOTSUP, "HTTP/2 stream frames are not wired yet");
        return -ENOTSUP;
    }
    result = connection->stream_handler(connection->stream_user, header, payload, output, error);
    if (result == 0) {
        janus_h2_connection_remove_if_closed(connection, header->stream_id);
    }
    return result;
}

static int janus_h2_connection_handle_data(janus_h2_connection_t *connection,
                                           const janus_h2_frame_header_t *header,
                                           const unsigned char *payload, janus_buffer_t *output,
                                           janus_error_t *error) {
    janus_h2_stream_t *stream = janus_h2_connection_find_stream(connection, header->stream_id);
    int64_t size = (int64_t)header->length;
    int result;

    if (stream == NULL) {
        if (header->stream_id <= connection->last_stream_id) {
            return janus_h2_connection_send_rst(output, header->stream_id,
                                                JANUS_H2_ERROR_STREAM_CLOSED, error);
        }
        JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 DATA on idle stream");
        return -EINVAL;
    }
    if (stream->state == JANUS_H2_STREAM_HALF_CLOSED_REMOTE) {
        return janus_h2_connection_send_rst(output, header->stream_id, JANUS_H2_ERROR_STREAM_CLOSED,
                                            error);
    }
    if (size > stream->recv_window) {
        size_t index = janus_h2_connection_find_stream_index(connection, header->stream_id);

        result = janus_h2_connection_send_rst(output, header->stream_id,
                                              JANUS_H2_ERROR_FLOW_CONTROL_ERROR, error);
        if (result == 0 && index != SIZE_MAX) {
            janus_h2_connection_remove_stream(connection, index);
        }
        return result;
    }
    if (size > connection->recv_window) {
        JANUS_ERROR_SET(error, -ERANGE, "HTTP/2 connection flow-control window exceeded");
        return -ERANGE;
    }
    stream->recv_window -= size;
    connection->recv_window -= size;
    if (size != 0) {
        result = janus_h2_window_update_encode(output, header->stream_id, (uint32_t)size);
        if (result == 0) {
            result = janus_h2_window_update_encode(output, 0, (uint32_t)size);
        }
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to send HTTP/2 WINDOW_UPDATE");
            return result;
        }
        stream->recv_window += size;
        connection->recv_window += size;
    }
    if ((header->flags & JANUS_H2_FLAG_END_STREAM) != 0) {
        janus_h2_stream_mark_remote_closed(stream);
    }
    if (connection->stream_handler == NULL) {
        JANUS_ERROR_SET(error, -ENOTSUP, "HTTP/2 stream frames are not wired yet");
        return -ENOTSUP;
    }
    {
        int handler_result =
            connection->stream_handler(connection->stream_user, header, payload, output, error);

        if (handler_result == 0) {
            janus_h2_connection_remove_if_closed(connection, header->stream_id);
        }
        return handler_result;
    }
}

static int janus_h2_connection_handle_window_update(janus_h2_connection_t *connection,
                                                    const janus_h2_frame_header_t *header,
                                                    const unsigned char *payload,
                                                    janus_buffer_t *output, janus_error_t *error) {
    uint32_t increment = (((uint32_t)payload[0] & 0x7fu) << 24) | ((uint32_t)payload[1] << 16) |
                         ((uint32_t)payload[2] << 8) | (uint32_t)payload[3];
    int64_t next;

    if (header->stream_id == 0) {
        next = connection->send_window + (int64_t)increment;
        if (next > (int64_t)JANUS_H2_MAX_FLOW_WINDOW) {
            JANUS_ERROR_SET(error, -ERANGE, "HTTP/2 connection flow-control window overflow");
            return -ERANGE;
        }
        connection->send_window = next;
        return 0;
    }

    {
        janus_h2_stream_t *stream = janus_h2_connection_find_stream(connection, header->stream_id);

        if (stream == NULL) {
            return 0;
        }
        next = stream->send_window + (int64_t)increment;
        if (next > (int64_t)JANUS_H2_MAX_FLOW_WINDOW) {
            size_t index = janus_h2_connection_find_stream_index(connection, header->stream_id);
            int result = janus_h2_connection_send_rst(output, header->stream_id,
                                                      JANUS_H2_ERROR_FLOW_CONTROL_ERROR, error);

            if (result == 0 && index != SIZE_MAX) {
                janus_h2_connection_remove_stream(connection, index);
            }
            return result;
        }
        stream->send_window = next;
    }
    return 0;
}

static int janus_h2_connection_handle_continuation(janus_h2_connection_t *connection,
                                                   const janus_h2_frame_header_t *header,
                                                   const unsigned char *payload,
                                                   janus_buffer_t *output, janus_error_t *error) {
    int result;

    if (!connection->continuation_active ||
        header->stream_id != connection->continuation_stream_id) {
        JANUS_ERROR_SET(error, -EINVAL, "unexpected HTTP/2 CONTINUATION");
        return -EINVAL;
    }
    if (connection->continuation_count >= JANUS_H2_MAX_CONTINUATIONS ||
        header->length > JANUS_H2_MAX_HEADER_BLOCK_BYTES - connection->continuation_bytes) {
        JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 header continuation limit exceeded");
        return janus_h2_connection_fail(connection, output, JANUS_H2_ERROR_COMPRESSION_ERROR,
                                        -E2BIG, error);
    }
    connection->continuation_count++;
    connection->continuation_bytes += header->length;
    if (connection->stream_handler == NULL) {
        JANUS_ERROR_SET(error, -ENOTSUP, "HTTP/2 stream frames are not wired yet");
        return -ENOTSUP;
    }
    result = connection->stream_handler(connection->stream_user, header, payload, output, error);
    if (result == 0 && (header->flags & JANUS_H2_FLAG_END_HEADERS) != 0) {
        connection->continuation_active = false;
        connection->continuation_count = 0;
        connection->continuation_bytes = 0;
    }
    return result;
}

static int janus_h2_connection_handle_rst_stream(janus_h2_connection_t *connection,
                                                 const janus_h2_frame_header_t *header,
                                                 janus_error_t *error) {
    size_t index = janus_h2_connection_find_stream_index(connection, header->stream_id);

    (void)error;
    if (index != SIZE_MAX) {
        janus_h2_connection_remove_stream(connection, index);
    }
    if (connection->reset_handler != NULL) {
        connection->reset_handler(connection->reset_user, header->stream_id);
    }
    return 0;
}

static int janus_h2_connection_send_settings(janus_h2_connection_t *connection,
                                             janus_buffer_t *output, janus_error_t *error) {
    janus_buffer_t payload;
    int result;

    if (janus_buffer_init(&payload, 64) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 SETTINGS");
        return -ENOMEM;
    }
    result = janus_h2_settings_encode(&connection->local_settings, &payload);
    if (result == 0) {
        result = janus_h2_connection_append_frame(output, JANUS_H2_FRAME_SETTINGS, 0, 0,
                                                  janus_buffer_const_data(&payload),
                                                  janus_buffer_length(&payload));
    }
    janus_buffer_free(&payload);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to send HTTP/2 SETTINGS");
    }
    return result;
}

static int janus_h2_connection_handle_settings(janus_h2_connection_t *connection,
                                               const janus_h2_frame_header_t *header,
                                               const unsigned char *payload, janus_buffer_t *output,
                                               janus_error_t *error) {
    int result;

    if ((header->flags & JANUS_H2_FLAG_ACK) != 0) {
        if (connection->state == JANUS_H2_CONN_SETTINGS) {
            JANUS_ERROR_SET(error, -EINVAL, "first HTTP/2 SETTINGS frame cannot be ACK");
            return -EINVAL;
        }
        connection->settings_acked = true;
        return 0;
    }

    {
        int64_t old_initial = (int64_t)connection->peer_settings.initial_window_size;

        result = janus_h2_settings_parse(payload, header->length, &connection->peer_settings);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "invalid HTTP/2 SETTINGS payload");
            return result;
        }
        if (connection->peer_settings.has_initial_window_size) {
            int64_t delta = (int64_t)connection->peer_settings.initial_window_size - old_initial;
            size_t index;

            if (delta != 0) {
                for (index = 0; index < connection->stream_count; index++) {
                    int64_t next = connection->streams[index]->send_window + delta;

                    if (next > (int64_t)JANUS_H2_MAX_FLOW_WINDOW) {
                        JANUS_ERROR_SET(error, -ERANGE,
                                        "HTTP/2 INITIAL_WINDOW_SIZE overflows a stream window");
                        return -ERANGE;
                    }
                }
                for (index = 0; index < connection->stream_count; index++) {
                    connection->streams[index]->send_window += delta;
                }
            }
        }
    }
    result = janus_h2_connection_append_frame(output, JANUS_H2_FRAME_SETTINGS, JANUS_H2_FLAG_ACK, 0,
                                              NULL, 0);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to send HTTP/2 SETTINGS ACK");
        return result;
    }
    connection->state = JANUS_H2_CONN_OPEN;
    return 0;
}

static int janus_h2_connection_handle_frame(janus_h2_connection_t *connection,
                                            const janus_h2_frame_header_t *header,
                                            const unsigned char *payload, janus_buffer_t *output,
                                            janus_error_t *error) {
    int result;

    switch (header->type) {
        case JANUS_H2_FRAME_SETTINGS:
            return janus_h2_connection_handle_settings(connection, header, payload, output, error);
        case JANUS_H2_FRAME_PING:
            if ((header->flags & JANUS_H2_FLAG_ACK) != 0) {
                return 0;
            }
            result = janus_h2_connection_append_frame(output, JANUS_H2_FRAME_PING,
                                                      JANUS_H2_FLAG_ACK, 0, payload, 8);
            if (result != 0) {
                JANUS_ERROR_SET(error, result, "failed to send HTTP/2 PING ACK");
            }
            return result;
        case JANUS_H2_FRAME_GOAWAY:
            connection->state = JANUS_H2_CONN_CLOSED;
            return 0;
        case JANUS_H2_FRAME_HEADERS:
            return janus_h2_connection_handle_headers(connection, header, payload, output, error);
        case JANUS_H2_FRAME_DATA:
            return janus_h2_connection_handle_data(connection, header, payload, output, error);
        case JANUS_H2_FRAME_RST_STREAM:
            return janus_h2_connection_handle_rst_stream(connection, header, error);
        case JANUS_H2_FRAME_WINDOW_UPDATE:
            return janus_h2_connection_handle_window_update(connection, header, payload, output,
                                                            error);
        case JANUS_H2_FRAME_CONTINUATION:
            return janus_h2_connection_handle_continuation(connection, header, payload, output,
                                                           error);
        default:
            return 0;
    }
}

int janus_h2_connection_feed(janus_h2_connection_t *connection, const unsigned char *data,
                             size_t length, janus_buffer_t *output, janus_error_t *error) {
    int result;

    if (connection == NULL || output == NULL || (length != 0 && data == NULL)) {
        return -EINVAL;
    }
    if (connection->state == JANUS_H2_CONN_ERROR || connection->state == JANUS_H2_CONN_CLOSED) {
        return 0;
    }
    if (length != 0 && janus_buffer_append(&connection->input, data, length) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering HTTP/2 input");
        return -ENOMEM;
    }

    if (connection->state == JANUS_H2_CONN_PREFACE) {
        const unsigned char *preface = janus_buffer_const_data(&connection->input);
        size_t available = janus_buffer_length(&connection->input);
        size_t matched = 0;
        size_t index;

        for (index = 0; index < available && connection->preface_offset < JANUS_H2_PREFACE_LEN;
             index++) {
            if (preface[index] != (unsigned char)JANUS_H2_PREFACE[connection->preface_offset]) {
                connection->state = JANUS_H2_CONN_ERROR;
                JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 connection preface");
                return -EINVAL;
            }
            connection->preface_offset++;
            matched++;
        }
        if (connection->preface_offset < JANUS_H2_PREFACE_LEN) {
            janus_buffer_consume(&connection->input, available);
            return 0;
        }
        janus_buffer_consume(&connection->input, matched);
        connection->state = JANUS_H2_CONN_SETTINGS;
        result = janus_h2_connection_send_settings(connection, output, error);
        if (result != 0) {
            connection->state = JANUS_H2_CONN_ERROR;
            return result;
        }
    }

    for (;;) {
        janus_h2_frame_header_t header;
        const unsigned char *bytes = janus_buffer_const_data(&connection->input);
        size_t available = janus_buffer_length(&connection->input);
        const unsigned char *payload;

        if (available < 9) {
            return 0;
        }
        result = janus_h2_frame_header_parse(bytes, available,
                                             connection->local_settings.max_frame_size, &header);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "invalid HTTP/2 frame header");
            return janus_h2_connection_fail(connection, output,
                                            result == -E2BIG ? JANUS_H2_ERROR_FRAME_SIZE_ERROR
                                                             : JANUS_H2_ERROR_PROTOCOL_ERROR,
                                            result, error);
        }
        if (available < (size_t)header.length + 9u) {
            return 0;
        }
        payload = bytes + 9;
        result = janus_h2_frame_validate(&header, payload, header.length);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "invalid HTTP/2 frame");
            return janus_h2_connection_fail(connection, output, JANUS_H2_ERROR_PROTOCOL_ERROR,
                                            result, error);
        }
        if (connection->continuation_active &&
            (header.type != JANUS_H2_FRAME_CONTINUATION ||
             header.stream_id != connection->continuation_stream_id)) {
            JANUS_ERROR_SET(error, -EINVAL, "expected HTTP/2 CONTINUATION");
            return janus_h2_connection_fail(connection, output, JANUS_H2_ERROR_PROTOCOL_ERROR,
                                            -EINVAL, error);
        }
        if (connection->state == JANUS_H2_CONN_SETTINGS && header.type != JANUS_H2_FRAME_SETTINGS) {
            JANUS_ERROR_SET(error, -EINVAL, "expected HTTP/2 SETTINGS frame");
            return janus_h2_connection_fail(connection, output, JANUS_H2_ERROR_PROTOCOL_ERROR,
                                            -EINVAL, error);
        }
        result = janus_h2_connection_handle_frame(connection, &header, payload, output, error);
        if (result != 0) {
            uint32_t code = JANUS_H2_ERROR_PROTOCOL_ERROR;

            if (result == -ENOTSUP) {
                code = JANUS_H2_ERROR_INTERNAL_ERROR;
            } else if (result == -ERANGE) {
                code = JANUS_H2_ERROR_FLOW_CONTROL_ERROR;
            }
            return janus_h2_connection_fail(connection, output, code, result, error);
        }
        janus_buffer_consume(&connection->input, (size_t)header.length + 9u);
        if (connection->state == JANUS_H2_CONN_CLOSED) {
            return 0;
        }
    }
}
