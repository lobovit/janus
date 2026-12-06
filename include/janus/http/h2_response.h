/*
 * h2_response.h - HTTP/2 response frame writer.
 *
 * The caller owns the HPACK encoder context and output buffer. The writer
 * splits HEADERS into CONTINUATION frames when needed and enforces response
 * state transitions.
 */
#ifndef JANUS_HTTP_H2_RESPONSE_H
#define JANUS_HTTP_H2_RESPONSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/http/h2.h"

typedef struct janus_h2_response {
    janus_h2_hpack_context_t *hpack;
    janus_buffer_t *output;
    janus_buffer_t pending;
    int64_t *connection_window;
    int64_t *stream_window;
    uint32_t stream_id;
    uint32_t max_frame_size;
    bool headers_sent;
    bool pending_initialized;
    bool pending_end_stream;
    bool ended;
} janus_h2_response_t;

int janus_h2_response_init(janus_h2_response_t *response, janus_h2_hpack_context_t *hpack,
                           janus_buffer_t *output, uint32_t stream_id, uint32_t max_frame_size);
void janus_h2_response_destroy(janus_h2_response_t *response);
void janus_h2_response_set_windows(janus_h2_response_t *response, int64_t *connection_window,
                                   int64_t *stream_window);
int janus_h2_response_flush(janus_h2_response_t *response, janus_error_t *error);
bool janus_h2_header_fields_valid(const janus_h2_header_field_t *fields, size_t count);
int janus_h2_response_status_parse(const janus_h2_header_field_t *field, int *status);
int janus_h2_response_send_headers(janus_h2_response_t *response, int status,
                                   const janus_h2_header_field_t *fields, size_t count,
                                   bool end_stream, janus_error_t *error);
int janus_h2_response_write_data(janus_h2_response_t *response, const void *data, size_t length,
                                 bool end_stream, janus_error_t *error);
int janus_h2_response_end(janus_h2_response_t *response, const janus_h2_header_field_t *trailers,
                          size_t count, janus_error_t *error);

#endif /* JANUS_HTTP_H2_RESPONSE_H */
