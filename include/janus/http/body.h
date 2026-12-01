/*
 * body.h - Streaming HTTP body decoder.
 *
 * Supports Content-Length and strict chunked transfer coding. Chunk sizes are
 * overflow-checked, CRLF is mandatory, chunk extensions are bounded, and
 * trailers are validated and stored. The decoder never reads past the end of
 * the message, so pipelined bytes are preserved for the next request. Bytes
 * not reported in @consumed must be retained by the caller and fed again.
 */
#ifndef JANUS_HTTP_BODY_H
#define JANUS_HTTP_BODY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/core/mem_pool.h"
#include "janus/http/headers.h"
#include "janus/http/limits.h"
#include "janus/http/request.h"

typedef int (*janus_http_body_sink_t)(void *context, const unsigned char *data, size_t length);

enum janus_http_body_result {
    JANUS_HTTP_BODY_ERROR = -1,
    JANUS_HTTP_BODY_NEED_MORE = 0,
    JANUS_HTTP_BODY_DONE = 1,
};

typedef struct janus_http_body_decoder {
    enum {
        JANUS_HTTP_BODY_STATE_FIXED = 0,
        JANUS_HTTP_BODY_STATE_CHUNK_SIZE,
        JANUS_HTTP_BODY_STATE_CHUNK_DATA,
        JANUS_HTTP_BODY_STATE_CHUNK_CRLF,
        JANUS_HTTP_BODY_STATE_TRAILERS,
        JANUS_HTTP_BODY_STATE_DONE,
        JANUS_HTTP_BODY_STATE_ERROR,
    } state;

    enum janus_http_body_mode mode;
    uint64_t remaining;
    uint64_t total;
    janus_buffer_t line;
    bool pending_cr;

    size_t max_chunk_line;
    size_t max_trailer_bytes;
    size_t max_trailer_count;
    size_t max_body_bytes;
    size_t trailer_bytes;
    size_t trailer_count;

    janus_pool_t *pool;
    janus_http_headers_t trailers;

    int error_status;
    janus_error_t error;
} janus_http_body_decoder_t;

int janus_http_body_decoder_init(janus_http_body_decoder_t *decoder, enum janus_http_body_mode mode,
                                 uint64_t content_length, const janus_http_limits_t *limits,
                                 janus_pool_t *pool);
void janus_http_body_decoder_destroy(janus_http_body_decoder_t *decoder);

int janus_http_body_decode(janus_http_body_decoder_t *decoder, const unsigned char *data,
                           size_t length, size_t *consumed, janus_http_body_sink_t sink,
                           void *context);

const janus_http_headers_t *janus_http_body_trailers(const janus_http_body_decoder_t *decoder);
int janus_http_body_error_status(const janus_http_body_decoder_t *decoder);
const janus_error_t *janus_http_body_error(const janus_http_body_decoder_t *decoder);

#endif /* JANUS_HTTP_BODY_H */
