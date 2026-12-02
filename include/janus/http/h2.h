/*
 * h2.h - HTTP/2 frame header and HPACK foundation.
 *
 * This is the first implementation layer: frame headers and the HPACK static
 * table with literal fields. Multiplexing, Huffman coding, dynamic tables and
 * the connection state machine are built on top of it.
 */
#ifndef JANUS_HTTP_H2_H
#define JANUS_HTTP_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"

#define JANUS_H2_PREFACE "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
#define JANUS_H2_PREFACE_LEN 24u

enum janus_h2_frame_type {
    JANUS_H2_FRAME_DATA = 0,
    JANUS_H2_FRAME_HEADERS = 1,
    JANUS_H2_FRAME_PRIORITY = 2,
    JANUS_H2_FRAME_RST_STREAM = 3,
    JANUS_H2_FRAME_SETTINGS = 4,
    JANUS_H2_FRAME_PUSH_PROMISE = 5,
    JANUS_H2_FRAME_PING = 6,
    JANUS_H2_FRAME_GOAWAY = 7,
    JANUS_H2_FRAME_WINDOW_UPDATE = 8,
    JANUS_H2_FRAME_CONTINUATION = 9,
};

enum janus_h2_flag {
    JANUS_H2_FLAG_END_STREAM = 0x1,
    JANUS_H2_FLAG_ACK = 0x1,
    JANUS_H2_FLAG_END_HEADERS = 0x4,
    JANUS_H2_FLAG_PADDED = 0x8,
    JANUS_H2_FLAG_PRIORITY = 0x20,
};

enum janus_h2_error {
    JANUS_H2_ERROR_NO_ERROR = 0x0,
    JANUS_H2_ERROR_PROTOCOL_ERROR = 0x1,
    JANUS_H2_ERROR_INTERNAL_ERROR = 0x2,
    JANUS_H2_ERROR_FLOW_CONTROL_ERROR = 0x3,
    JANUS_H2_ERROR_SETTINGS_TIMEOUT = 0x4,
    JANUS_H2_ERROR_STREAM_CLOSED = 0x5,
    JANUS_H2_ERROR_FRAME_SIZE_ERROR = 0x6,
    JANUS_H2_ERROR_REFUSED_STREAM = 0x7,
    JANUS_H2_ERROR_CANCEL = 0x8,
    JANUS_H2_ERROR_COMPRESSION_ERROR = 0x9,
    JANUS_H2_ERROR_CONNECT_ERROR = 0xa,
    JANUS_H2_ERROR_ENHANCE_YOUR_CALM = 0xb,
    JANUS_H2_ERROR_INADEQUATE_SECURITY = 0xc,
    JANUS_H2_ERROR_HTTP_1_1_REQUIRED = 0xd,
};

typedef struct janus_h2_frame_header {
    uint32_t length;
    uint8_t type;
    uint8_t flags;
    uint32_t stream_id;
} janus_h2_frame_header_t;

typedef struct janus_h2_header_field {
    const char *name;
    size_t name_len;
    const char *value;
    size_t value_len;
} janus_h2_header_field_t;

typedef struct janus_h2_settings {
    uint32_t header_table_size;
    uint32_t max_concurrent_streams;
    uint32_t initial_window_size;
    uint32_t max_frame_size;
    uint32_t max_header_list_size;
    bool enable_push;
    bool has_header_table_size;
    bool has_max_concurrent_streams;
    bool has_initial_window_size;
    bool has_max_frame_size;
    bool has_max_header_list_size;
    bool has_enable_push;
} janus_h2_settings_t;

typedef struct janus_h2_hpack_context janus_h2_hpack_context_t;

bool janus_h2_preface_matches(const unsigned char *data, size_t length);
int janus_h2_preface_feed(size_t *offset, const unsigned char *data, size_t length, bool *complete);

int janus_h2_frame_header_parse(const unsigned char *data, size_t length, uint32_t max_frame_size,
                                janus_h2_frame_header_t *out);
int janus_h2_frame_header_encode(const janus_h2_frame_header_t *header, unsigned char out[9]);
int janus_h2_frame_validate(const janus_h2_frame_header_t *header, const unsigned char *payload,
                            size_t length);
int janus_h2_goaway_encode(janus_buffer_t *output, uint32_t last_stream_id, uint32_t error_code,
                           const char *debug, size_t debug_len);
int janus_h2_goaway_parse(const unsigned char *payload, size_t length, uint32_t *last_stream_id,
                          uint32_t *error_code, const unsigned char **debug, size_t *debug_len);
int janus_h2_rst_stream_encode(janus_buffer_t *output, uint32_t stream_id, uint32_t error_code);
int janus_h2_window_update_encode(janus_buffer_t *output, uint32_t stream_id, uint32_t increment);
int janus_h2_hpack_context_init(janus_h2_hpack_context_t **out, size_t max_size);
void janus_h2_hpack_context_destroy(janus_h2_hpack_context_t *context);
void janus_h2_settings_defaults(janus_h2_settings_t *settings);
int janus_h2_settings_parse(const unsigned char *payload, size_t length,
                            janus_h2_settings_t *settings);
int janus_h2_settings_encode(const janus_h2_settings_t *settings, janus_buffer_t *output);

int janus_h2_hpack_decode_context(janus_h2_hpack_context_t *context, const unsigned char *data,
                                  size_t length, janus_h2_header_field_t *fields, size_t capacity,
                                  size_t *count, size_t *consumed, size_t max_header_list);
int janus_h2_hpack_encode_context(janus_h2_hpack_context_t *context,
                                  const janus_h2_header_field_t *fields, size_t count,
                                  janus_buffer_t *output);

int janus_h2_hpack_decode(const unsigned char *data, size_t length, janus_h2_header_field_t *fields,
                          size_t capacity, size_t *count, size_t *consumed, size_t max_header_list);
int janus_h2_hpack_encode(const janus_h2_header_field_t *fields, size_t count,
                          janus_buffer_t *output);

#endif /* JANUS_HTTP_H2_H */
