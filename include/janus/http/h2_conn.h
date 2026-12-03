/*
 * h2_conn.h - HTTP/2 connection preface and control-frame state machine.
 *
 * Stream frames are validated but not dispatched yet. ALPN/h2c and request
 * handling are wired only after this layer is connected to a listener.
 */
#ifndef JANUS_HTTP_H2_CONN_H
#define JANUS_HTTP_H2_CONN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/http/h2.h"

typedef enum janus_h2_connection_state {
    JANUS_H2_CONN_PREFACE = 0,
    JANUS_H2_CONN_SETTINGS,
    JANUS_H2_CONN_OPEN,
    JANUS_H2_CONN_CLOSED,
    JANUS_H2_CONN_ERROR,
} janus_h2_connection_state_t;

typedef enum janus_h2_stream_state {
    JANUS_H2_STREAM_IDLE = 0,
    JANUS_H2_STREAM_OPEN,
    JANUS_H2_STREAM_HALF_CLOSED_REMOTE,
    JANUS_H2_STREAM_HALF_CLOSED_LOCAL,
    JANUS_H2_STREAM_CLOSED,
} janus_h2_stream_state_t;

typedef struct janus_h2_stream {
    uint32_t stream_id;
    janus_h2_stream_state_t state;
    int64_t recv_window;
    int64_t send_window;
} janus_h2_stream_t;

typedef int (*janus_h2_stream_handler_t)(void *user, const janus_h2_frame_header_t *header,
                                         const unsigned char *payload, janus_buffer_t *output,
                                         janus_error_t *error);
typedef void (*janus_h2_reset_handler_t)(void *user, uint32_t stream_id);

typedef struct janus_h2_connection {
    janus_h2_connection_state_t state;
    size_t preface_offset;
    janus_h2_settings_t local_settings;
    janus_h2_settings_t peer_settings;
    janus_buffer_t input;
    janus_h2_stream_handler_t stream_handler;
    void *stream_user;
    janus_h2_reset_handler_t reset_handler;
    void *reset_user;
    janus_h2_stream_t *streams;
    size_t stream_count;
    size_t stream_capacity;
    uint32_t last_stream_id;
    uint32_t continuation_stream_id;
    uint32_t continuation_count;
    size_t continuation_bytes;
    uint32_t refused_streams;
    int64_t recv_window;
    int64_t send_window;
    bool continuation_active;
    bool settings_acked;
} janus_h2_connection_t;

int janus_h2_connection_init(janus_h2_connection_t *connection,
                             const janus_h2_settings_t *local_settings);
void janus_h2_connection_set_stream_handler(janus_h2_connection_t *connection,
                                            janus_h2_stream_handler_t handler, void *user);
void janus_h2_connection_set_reset_handler(janus_h2_connection_t *connection,
                                           janus_h2_reset_handler_t handler, void *user);
void janus_h2_connection_destroy(janus_h2_connection_t *connection);
int janus_h2_connection_feed(janus_h2_connection_t *connection, const unsigned char *data,
                             size_t length, janus_buffer_t *output, janus_error_t *error);

#endif /* JANUS_HTTP_H2_CONN_H */
