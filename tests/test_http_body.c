#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/core/mem_pool.h"
#include "janus/http/body.h"

typedef struct jt_body_sink {
    unsigned char data[64];
    size_t length;
} jt_body_sink_t;

static int jt_body_collect(void *context, const unsigned char *data, size_t length) {
    jt_body_sink_t *sink = (jt_body_sink_t *)context;

    if (sink == NULL || data == NULL) {
        return -1;
    }
    if (sink->length > sizeof(sink->data) - length) {
        return -1;
    }
    memcpy(sink->data + sink->length, data, length);
    sink->length += length;
    return 0;
}

static int jt_body_fail(void *context, const unsigned char *data, size_t length) {
    (void)context;
    (void)data;
    (void)length;
    return -1;
}

int test_http_body_fixed(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    jt_body_sink_t sink = {{0}, 0};
    size_t consumed = 0;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CONTENT_LENGTH, 5, &limits, pool),
        0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)"hel", 3, &consumed,
                                            jt_body_collect, &sink),
                     JANUS_HTTP_BODY_NEED_MORE);
    JT_ASSERT_EQ_U64(consumed, 3);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)"lo", 2, &consumed,
                                            jt_body_collect, &sink),
                     JANUS_HTTP_BODY_DONE);
    JT_ASSERT_EQ_U64(consumed, 2);
    JT_ASSERT_EQ_U64(sink.length, 5);
    JT_ASSERT_MEM_EQ(sink.data, "hello", 5);
    janus_http_body_decoder_destroy(&decoder);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CONTENT_LENGTH, 0, &limits, pool),
        0);
    JT_ASSERT_EQ_I64(
        janus_http_body_decode(&decoder, (const unsigned char *)"", 0, &consumed, NULL, NULL),
        JANUS_HTTP_BODY_DONE);
    janus_http_body_decoder_destroy(&decoder);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_body_chunked(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    jt_body_sink_t sink = {{0}, 0};
    const char *body = "5\r\nhello\r\n0\r\n\r\n";
    const char *extension_body = "5;foo=bar\r\nhello\r\n0\r\n\r\n";
    size_t consumed = 0;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)body, strlen(body),
                                            &consumed, jt_body_collect, &sink),
                     JANUS_HTTP_BODY_DONE);
    JT_ASSERT_EQ_U64(consumed, strlen(body));
    JT_ASSERT_EQ_U64(sink.length, 5);
    JT_ASSERT_MEM_EQ(sink.data, "hello", 5);
    janus_http_body_decoder_destroy(&decoder);

    memset(&sink, 0, sizeof(sink));
    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)extension_body,
                                            strlen(extension_body), &consumed, jt_body_collect,
                                            &sink),
                     JANUS_HTTP_BODY_DONE);
    JT_ASSERT_EQ_U64(sink.length, 5);
    janus_http_body_decoder_destroy(&decoder);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_body_errors(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    jt_body_sink_t sink = {{0}, 0};
    size_t consumed = 0;

    const char *overflow = "FFFFFFFFFFFFFFFFF\r\n";
    const char *bad_crlf = "5\r\nhelloXX\r\n0\r\n\r\n";
    const char *bare_lf = "5\nhello\n0\n\n";

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)overflow,
                                            strlen(overflow), &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_ERROR);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 400);
    janus_http_body_decoder_destroy(&decoder);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)bad_crlf,
                                            strlen(bad_crlf), &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_ERROR);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 400);
    janus_http_body_decoder_destroy(&decoder);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)bare_lf,
                                            strlen(bare_lf), &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_ERROR);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 400);
    janus_http_body_decoder_destroy(&decoder);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CONTENT_LENGTH, 5, &limits, pool),
        0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)"x", 1, &consumed,
                                            jt_body_fail, &sink),
                     JANUS_HTTP_BODY_ERROR);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 500);
    janus_http_body_decoder_destroy(&decoder);

    limits.max_body_bytes = 4;
    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CONTENT_LENGTH, 5, &limits, pool),
        -E2BIG);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 413);
    janus_http_body_decoder_destroy(&decoder);

    janus_http_limits_defaults(&limits);
    limits.max_body_bytes = 4;
    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder,
                                            (const unsigned char *)"5\r\nhello\r\n0\r\n\r\n", 15,
                                            &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_ERROR);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 413);
    janus_http_body_decoder_destroy(&decoder);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_body_trailers(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    const janus_http_headers_t *trailers;
    const janus_http_header_t *entry;
    const char *body = "0\r\nX-Trailer: value\r\n\r\n";
    const char *forbidden = "0\r\nContent-Length: 1\r\n\r\n";
    size_t consumed = 0;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)body, strlen(body),
                                            &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_DONE);
    trailers = janus_http_body_trailers(&decoder);
    JT_ASSERT_NOT_NULL(trailers);
    JT_ASSERT_EQ_U64(janus_http_headers_count(trailers), 1);
    entry = janus_http_headers_get_cstr(trailers, "x-trailer");
    JT_ASSERT_NOT_NULL(entry);
    JT_ASSERT_STR_EQ(entry->value, "value");
    janus_http_body_decoder_destroy(&decoder);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)forbidden,
                                            strlen(forbidden), &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_ERROR);
    JT_ASSERT_EQ_I64(janus_http_body_error_status(&decoder), 400);
    janus_http_body_decoder_destroy(&decoder);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_body_pipeline(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    const char *data = "5\r\nhello\r\n0\r\n\r\nEXTRA";
    size_t consumed = 0;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool), 0);
    JT_ASSERT_EQ_I64(janus_http_body_decode(&decoder, (const unsigned char *)data, strlen(data),
                                            &consumed, NULL, NULL),
                     JANUS_HTTP_BODY_DONE);
    JT_ASSERT_EQ_U64(consumed, 15);
    JT_ASSERT(consumed < strlen(data));
    janus_http_body_decoder_destroy(&decoder);

    janus_pool_destroy(pool);
    return 0;
}
