#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/core/buffer.h"
#include "janus/http/h2.h"
#include "janus/http/h2_conn.h"

static int jt_h2_conn_init(janus_h2_connection_t *connection) {
    janus_h2_settings_t settings;

    janus_h2_settings_defaults(&settings);
    settings.has_max_concurrent_streams = true;
    settings.max_concurrent_streams = 128;
    return janus_h2_connection_init(connection, &settings);
}

int test_h2_connection_settings(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00,
                                                    0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x64};
    static const unsigned char ping[] = {0x00, 0x00, 0x08, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    static const unsigned char goaway[] = {0x00, 0x00, 0x08, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
                                           0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    janus_h2_connection_t connection;
    janus_h2_frame_header_t header;
    janus_buffer_t output;
    janus_error_t error;

    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 256), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_SETTINGS);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_OPEN);
    JT_ASSERT(connection.settings_acked == false);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_SETTINGS);
    JT_ASSERT_EQ_U64(header.stream_id, 0);
    JT_ASSERT_EQ_U64(header.flags, 0);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(
                         janus_buffer_const_data(&output) + 9u + header.length,
                         janus_buffer_length(&output) - 9u - header.length, 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_SETTINGS);
    JT_ASSERT_EQ_U64(header.flags, JANUS_H2_FLAG_ACK);
    JT_ASSERT_EQ_U64(header.length, 0);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, ping, sizeof(ping), &output, &error), 0);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_PING);
    JT_ASSERT_EQ_U64(header.flags, JANUS_H2_FLAG_ACK);
    JT_ASSERT_EQ_U64(header.length, 8);

    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, goaway, sizeof(goaway), &output, &error),
                     0);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_CLOSED);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_errors(void) {
    static const unsigned char ping[] = {0x00, 0x00, 0x08, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    janus_h2_connection_t connection;
    janus_buffer_t output;
    janus_error_t error;

    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 64), 0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, (const unsigned char *)"PRI X", 5, &output, &error),
        -EINVAL);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_ERROR);
    janus_h2_connection_destroy(&connection);
    janus_buffer_clear(&output);

    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, ping, sizeof(ping), &output, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_ERROR);
    janus_h2_connection_destroy(&connection);
    janus_buffer_free(&output);
    return 0;
}

typedef struct jt_h2_stream_state {
    size_t frames;
    uint8_t last_type;
    uint32_t last_stream;
} jt_h2_stream_state_t;

static int jt_h2_stream_handler(void *user, const janus_h2_frame_header_t *header,
                                const unsigned char *payload, janus_buffer_t *output,
                                janus_error_t *error) {
    jt_h2_stream_state_t *state = (jt_h2_stream_state_t *)user;

    (void)payload;
    (void)output;
    (void)error;
    state->frames++;
    state->last_type = header->type;
    state->last_stream = header->stream_id;
    return 0;
}

int test_h2_connection_dispatch(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char headers[] = {0x00, 0x00, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x01};
    janus_h2_connection_t connection;
    jt_h2_stream_state_t stream;
    janus_buffer_t output;
    janus_error_t error;

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 64), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);
    JT_ASSERT_EQ_U64(stream.frames, 1);
    JT_ASSERT_EQ_I64(stream.last_type, JANUS_H2_FRAME_HEADERS);
    JT_ASSERT_EQ_U64(stream.last_stream, 1);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_headers_after_end_stream(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char headers_end_stream[] = {0x00, 0x00, 0x00, 0x01, 0x05,
                                                       0x00, 0x00, 0x00, 0x01};
    static const unsigned char headers_again[] = {0x00, 0x00, 0x00, 0x01, 0x04,
                                                  0x00, 0x00, 0x00, 0x01};
    janus_h2_connection_t connection;
    jt_h2_stream_state_t stream;
    janus_h2_frame_header_t header;
    janus_buffer_t output;
    janus_error_t error;

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 128), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, headers_end_stream,
                                              sizeof(headers_end_stream), &output, &error),
                     0);
    JT_ASSERT_EQ_U64(stream.frames, 1);
    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, headers_again, sizeof(headers_again),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_OPEN);
    JT_ASSERT_EQ_U64(stream.frames, 1);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_RST_STREAM);
    JT_ASSERT_EQ_U64(header.stream_id, 1);
    JT_ASSERT_EQ_U64(header.length, 4);
    JT_ASSERT_EQ_U64(((uint32_t)janus_buffer_const_data(&output)[9] << 24) |
                         ((uint32_t)janus_buffer_const_data(&output)[10] << 16) |
                         ((uint32_t)janus_buffer_const_data(&output)[11] << 8) |
                         (uint32_t)janus_buffer_const_data(&output)[12],
                     JANUS_H2_ERROR_STREAM_CLOSED);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_goaway_on_error(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char bad_ping[] = {0x00, 0x00, 0x07, 0x06, 0x00, 0x00, 0x00, 0x00,
                                             0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    janus_h2_connection_t connection;
    janus_h2_frame_header_t header;
    const unsigned char *debug = NULL;
    size_t debug_len = 0;
    uint32_t last_stream_id = 0;
    uint32_t error_code = 0;
    janus_buffer_t output;
    janus_error_t error;

    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 128), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, bad_ping, sizeof(bad_ping), &output, &error),
        -EINVAL);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_ERROR);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_GOAWAY);
    JT_ASSERT_EQ_U64(header.stream_id, 0);
    JT_ASSERT_EQ_I64(janus_h2_goaway_parse(janus_buffer_const_data(&output) + 9u, header.length,
                                           &last_stream_id, &error_code, &debug, &debug_len),
                     0);
    JT_ASSERT_EQ_U64(last_stream_id, 0);
    JT_ASSERT_EQ_U64(error_code, JANUS_H2_ERROR_PROTOCOL_ERROR);
    JT_ASSERT_EQ_U64(debug_len, 0);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_stream_continuation(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char headers_open[] = {0x00, 0x00, 0x00, 0x01, 0x00,
                                                 0x00, 0x00, 0x00, 0x01};
    static const unsigned char continuation[] = {0x00, 0x00, 0x00, 0x09, 0x04,
                                                 0x00, 0x00, 0x00, 0x01};
    static const unsigned char ping[] = {0x00, 0x00, 0x08, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00,
                                         0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    static const unsigned char rst[] = {0x00, 0x00, 0x04, 0x03, 0x00, 0x00, 0x00,
                                        0x00, 0x01, 0x00, 0x00, 0x00, 0x08};
    janus_h2_connection_t connection;
    jt_h2_stream_state_t stream;
    janus_buffer_t output;
    janus_error_t error;

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 128), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers_open, sizeof(headers_open), &output, &error),
        0);
    JT_ASSERT(connection.continuation_active);
    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, ping, sizeof(ping), &output, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_ERROR);
    janus_h2_connection_destroy(&connection);

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers_open, sizeof(headers_open), &output, &error),
        0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, continuation, sizeof(continuation), &output, &error),
        0);
    JT_ASSERT(connection.continuation_active == false);
    JT_ASSERT_EQ_U64(stream.frames, 2);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, rst, sizeof(rst), &output, &error), 0);
    JT_ASSERT_EQ_U64(connection.stream_count, 0);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_refused_stream_limit(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    unsigned char headers[] = {0x00, 0x00, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x01};
    janus_h2_connection_t connection;
    janus_h2_settings_t settings;
    jt_h2_stream_state_t stream;
    janus_buffer_t output;
    janus_error_t error;
    const unsigned char *debug = NULL;
    size_t debug_len = 0;
    size_t offset = 0;
    uint32_t last_stream_id = 0;
    uint32_t error_code = 1;
    bool saw_goaway = false;
    size_t index;

    memset(&stream, 0, sizeof(stream));
    janus_h2_settings_defaults(&settings);
    settings.has_max_concurrent_streams = true;
    settings.max_concurrent_streams = 1;
    JT_ASSERT_EQ_I64(janus_h2_connection_init(&connection, &settings), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 1024), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    for (index = 0; index < 101u; index++) {
        headers[8] = (unsigned char)(2u * index + 1u);
        JT_ASSERT_EQ_I64(
            janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);
    }
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_OPEN);
    headers[8] = (unsigned char)(2u * 101u + 1u);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_CLOSED);
    JT_ASSERT_EQ_U64(stream.frames, 1);
    while (offset + 9u <= janus_buffer_length(&output)) {
        janus_h2_frame_header_t header;

        JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output) + offset,
                                                     janus_buffer_length(&output) - offset, 16384,
                                                     &header),
                         0);
        if (header.type == JANUS_H2_FRAME_GOAWAY) {
            JT_ASSERT_EQ_I64(janus_h2_goaway_parse(janus_buffer_const_data(&output) + offset + 9u,
                                                   header.length, &last_stream_id, &error_code,
                                                   &debug, &debug_len),
                             0);
            saw_goaway = true;
        }
        offset += 9u + header.length;
    }
    JT_ASSERT(saw_goaway);
    JT_ASSERT_EQ_U64(error_code, JANUS_H2_ERROR_NO_ERROR);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_flow_control(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char headers[] = {0x00, 0x00, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x01};
    static const unsigned char data[] = {0x00, 0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
                                         0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    static const unsigned char window_update[] = {0x00, 0x00, 0x04, 0x08, 0x00, 0x00, 0x00,
                                                  0x00, 0x01, 0x00, 0x00, 0x00, 0x64};
    janus_h2_connection_t connection;
    jt_h2_stream_state_t stream;
    janus_buffer_t output;
    janus_h2_frame_header_t header;
    janus_error_t error;

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 128), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, data, sizeof(data), &output, &error), 0);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_WINDOW_UPDATE);
    JT_ASSERT_EQ_U64(header.stream_id, 1);
    JT_ASSERT_EQ_U64(janus_buffer_const_data(&output)[12], 10);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output) + 13u,
                                                 janus_buffer_length(&output) - 13u, 16384,
                                                 &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_WINDOW_UPDATE);
    JT_ASSERT_EQ_U64(header.stream_id, 0);
    JT_ASSERT_EQ_U64(janus_buffer_const_data(&output)[25], 10);

    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, window_update, sizeof(window_update),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(connection.streams[0]->send_window, 65635);

    connection.streams[0]->recv_window = 5;
    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, data, sizeof(data), &output, &error), 0);
    JT_ASSERT_EQ_U64(connection.stream_count, 0);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_RST_STREAM);
    JT_ASSERT_EQ_U64(header.stream_id, 1);
    JT_ASSERT_EQ_U64(((uint32_t)janus_buffer_const_data(&output)[9] << 24) |
                         ((uint32_t)janus_buffer_const_data(&output)[10] << 16) |
                         ((uint32_t)janus_buffer_const_data(&output)[11] << 8) |
                         (uint32_t)janus_buffer_const_data(&output)[12],
                     JANUS_H2_ERROR_FLOW_CONTROL_ERROR);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_stream_lifecycle(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    unsigned char headers[] = {0x00, 0x00, 0x00, 0x01, 0x05, 0x00, 0x00, 0x00, 0x01};
    unsigned char data_end[] = {0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01};
    janus_h2_connection_t connection;
    jt_h2_stream_state_t stream;
    janus_buffer_t output;
    janus_error_t error;
    bool closed = false;
    size_t index;

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 256), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);

    for (index = 0; index < 101u; index++) {
        uint32_t stream_id = (uint32_t)(2u * index + 1u);

        headers[5] = (unsigned char)(stream_id >> 24);
        headers[6] = (unsigned char)(stream_id >> 16);
        headers[7] = (unsigned char)(stream_id >> 8);
        headers[8] = (unsigned char)stream_id;
        JT_ASSERT_EQ_I64(
            janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);
        JT_ASSERT_EQ_I64(janus_h2_connection_stream_close_local(&connection, stream_id, &closed),
                         0);
        JT_ASSERT(closed);
        JT_ASSERT_EQ_U64(connection.stream_count, 0);
    }
    JT_ASSERT_EQ_I64(connection.state, JANUS_H2_CONN_OPEN);
    JT_ASSERT_EQ_U64(stream.frames, 101);

    headers[4] = JANUS_H2_FLAG_END_HEADERS;
    headers[5] = 0x00;
    headers[6] = 0x00;
    headers[7] = 0x00;
    headers[8] = 203;
    data_end[5] = 0x00;
    data_end[6] = 0x00;
    data_end[7] = 0x00;
    data_end[8] = 203;
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_stream_close_local(&connection, 203, &closed), 0);
    JT_ASSERT(!closed);
    JT_ASSERT_EQ_U64(connection.stream_count, 1);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, data_end, sizeof(data_end), &output, &error), 0);
    JT_ASSERT_EQ_U64(connection.stream_count, 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_stream_close_local(&connection, 203, &closed), 0);
    JT_ASSERT(closed);

    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}

int test_h2_connection_initial_window_update(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char headers[] = {0x00, 0x00, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x01};
    static const unsigned char window_1000[] = {0x00, 0x00, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00,
                                                0x00, 0x00, 0x04, 0x00, 0x00, 0x03, 0xe8};
    static const unsigned char window_2000[] = {0x00, 0x00, 0x06, 0x04, 0x00, 0x00, 0x00, 0x00,
                                                0x00, 0x00, 0x04, 0x00, 0x00, 0x07, 0xd0};
    janus_h2_connection_t connection;
    jt_h2_stream_state_t stream;
    janus_buffer_t output;
    janus_error_t error;

    memset(&stream, 0, sizeof(stream));
    JT_ASSERT_EQ_I64(jt_h2_conn_init(&connection), 0);
    janus_h2_connection_set_stream_handler(&connection, jt_h2_stream_handler, &stream);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 128), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, headers, sizeof(headers), &output, &error), 0);
    JT_ASSERT_EQ_I64(connection.streams[0]->send_window, 65535);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, window_1000, sizeof(window_1000), &output, &error),
        0);
    JT_ASSERT_EQ_I64(connection.streams[0]->send_window, 1000);
    JT_ASSERT_EQ_I64(
        janus_h2_connection_feed(&connection, window_2000, sizeof(window_2000), &output, &error),
        0);
    JT_ASSERT_EQ_I64(connection.streams[0]->send_window, 2000);
    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}
