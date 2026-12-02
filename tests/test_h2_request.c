#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/h2.h"
#include "janus/http/h2_request.h"
#include "janus/http/headers.h"
#include "janus/http/limits.h"
#include "janus/http/request.h"

static int jt_h2_request_decode(const janus_h2_header_field_t *fields, size_t count,
                                janus_http_request_t *request, janus_pool_t **pool_out,
                                janus_h2_hpack_context_t **decoder_out, janus_error_t *error) {
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_buffer_t encoded;
    janus_h2_header_field_t decoded[16];
    janus_pool_t *pool;
    size_t decoded_count = 0;
    size_t consumed = 0;
    int result;

    *pool_out = NULL;
    *decoder_out = NULL;
    pool = janus_pool_create(0);
    if (pool == NULL) {
        return -ENOMEM;
    }
    janus_http_request_init(request, pool);
    if (janus_buffer_init(&encoded, 128) != 0) {
        janus_pool_destroy(pool);
        return -ENOMEM;
    }
    result = janus_h2_hpack_context_init(&encoder, 4096);
    if (result == 0) {
        result = janus_h2_hpack_context_init(&decoder, 4096);
    }
    if (result == 0) {
        result = janus_h2_hpack_encode_context(encoder, fields, count, &encoded);
    }
    if (result == 0) {
        result = janus_h2_hpack_decode_context(
            decoder, janus_buffer_const_data(&encoded), janus_buffer_length(&encoded), decoded,
            sizeof(decoded) / sizeof(decoded[0]), &decoded_count, &consumed, 65536);
    }
    if (result == 0 && consumed != janus_buffer_length(&encoded)) {
        result = -EINVAL;
    }
    if (result == 0) {
        result = janus_h2_request_from_headers(decoded, decoded_count, true, NULL, request, error);
    }
    janus_h2_hpack_context_destroy(decoder);
    janus_h2_hpack_context_destroy(encoder);
    janus_buffer_free(&encoded);
    if (result != 0) {
        janus_pool_destroy(pool);
        return result;
    }
    *pool_out = pool;
    *decoder_out = NULL;
    return 0;
}

int test_h2_request_from_headers(void) {
    janus_h2_header_field_t fields[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":authority", 10, "Example.COM:8443", 16},
        {":path", 5, "/a/../b?x=1", 11},
        {"x-test", 6, "ok", 2},
    };
    janus_http_request_t request;
    janus_pool_t *pool = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_error_t error;
    const janus_http_header_t *header;

    JT_ASSERT_EQ_I64(jt_h2_request_decode(fields, sizeof(fields) / sizeof(fields[0]), &request,
                                          &pool, &decoder, &error),
                     0);
    JT_ASSERT_EQ_I64(request.method, JANUS_HTTP_METHOD_GET);
    JT_ASSERT_EQ_U64(request.method_len, 3);
    JT_ASSERT(memcmp(request.method_name, "GET", 3) == 0);
    JT_ASSERT_EQ_U64(request.scheme_len, 5);
    JT_ASSERT(memcmp(request.scheme, "https", 5) == 0);
    JT_ASSERT_EQ_U64(request.host_len, 11);
    JT_ASSERT(memcmp(request.host, "example.com", 11) == 0);
    JT_ASSERT_EQ_U64(request.port, 8443);
    JT_ASSERT(request.has_port);
    JT_ASSERT_EQ_U64(request.path_len, 2);
    JT_ASSERT(memcmp(request.path, "/b", 2) == 0);
    JT_ASSERT_EQ_U64(request.query_len, 3);
    JT_ASSERT(memcmp(request.query, "x=1", 3) == 0);
    JT_ASSERT(request.keep_alive);
    header = janus_http_headers_get_cstr(&request.headers, "x-test");
    JT_ASSERT(header != NULL);
    JT_ASSERT_EQ_U64(header->value_len, 2);
    JT_ASSERT(memcmp(header->value, "ok", 2) == 0);
    header = janus_http_headers_get_cstr(&request.headers, "host");
    JT_ASSERT(header != NULL);
    JT_ASSERT_EQ_U64(header->value_len, 16);
    JT_ASSERT(memcmp(header->value, "Example.COM:8443", 16) == 0);
    janus_pool_destroy(pool);
    return 0;
}

int test_h2_request_rejects_invalid_headers(void) {
    janus_h2_header_field_t missing_scheme[] = {
        {":method", 7, "GET", 3},
        {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},
    };
    janus_h2_header_field_t uppercase[] = {
        {":method", 7, "GET", 3}, {":scheme", 7, "https", 5}, {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},     {"X-Test", 6, "ok", 2},
    };
    janus_h2_header_field_t connection[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},
        {"connection", 10, "close", 5},
    };
    janus_h2_header_field_t late_pseudo[] = {
        {":method", 7, "GET", 3}, {":scheme", 7, "https", 5}, {":authority", 10, "example.com", 11},
        {"x-test", 6, "ok", 2},   {":path", 5, "/", 1},
    };
    janus_h2_header_field_t content_length[] = {
        {":method", 7, "POST", 4},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},
        {"content-length", 14, "12", 2},
    };
    janus_http_request_t request;
    janus_pool_t *pool = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_error_t error;

    JT_ASSERT_EQ_I64(jt_h2_request_decode(missing_scheme,
                                          sizeof(missing_scheme) / sizeof(missing_scheme[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(uppercase, sizeof(uppercase) / sizeof(uppercase[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(connection, sizeof(connection) / sizeof(connection[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(late_pseudo, sizeof(late_pseudo) / sizeof(late_pseudo[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(content_length,
                                          sizeof(content_length) / sizeof(content_length[0]),
                                          &request, &pool, &decoder, &error),
                     0);
    JT_ASSERT_EQ_I64(request.body_mode, JANUS_HTTP_BODY_CONTENT_LENGTH);
    JT_ASSERT_EQ_U64(request.content_length, 12);
    janus_pool_destroy(pool);
    return 0;
}

int test_h2_request_pseudo_header_rules(void) {
    janus_h2_header_field_t cookies[] = {
        {":method", 7, "GET", 3}, {":scheme", 7, "https", 5}, {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},     {"cookie", 6, "a=b", 3},    {"cookie", 6, "c=d", 3},
    };
    janus_h2_header_field_t asterisk_no_authority[] = {
        {":method", 7, "OPTIONS", 7},
        {":scheme", 7, "https", 5},
        {":path", 5, "*", 1},
    };
    janus_h2_header_field_t missing_authority[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":path", 5, "/", 1},
    };
    janus_h2_header_field_t host_only[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":path", 5, "/", 1},
        {"host", 4, "example.com", 11},
    };
    janus_h2_header_field_t connect_ok[] = {
        {":method", 7, "CONNECT", 7},
        {":authority", 10, "example.com:443", 15},
    };
    janus_h2_header_field_t connect_scheme[] = {
        {":method", 7, "CONNECT", 7},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com:443", 15},
    };
    janus_h2_header_field_t connect_path[] = {
        {":method", 7, "CONNECT", 7},
        {":authority", 10, "example.com:443", 15},
        {":path", 5, "/", 1},
    };
    janus_h2_header_field_t asterisk_ok[] = {
        {":method", 7, "OPTIONS", 7},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "*", 1},
    };
    janus_h2_header_field_t asterisk_bad[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "*", 1},
    };
    janus_h2_header_field_t whitespace_value[] = {
        {":method", 7, "GET", 3}, {":scheme", 7, "https", 5}, {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},     {"x-test", 6, " ok ", 4},
    };
    janus_http_request_t request;
    janus_pool_t *pool = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_error_t error;
    const janus_http_header_t *header;

    JT_ASSERT_EQ_I64(jt_h2_request_decode(cookies, sizeof(cookies) / sizeof(cookies[0]), &request,
                                          &pool, &decoder, &error),
                     0);
    header = janus_http_headers_get_cstr(&request.headers, "cookie");
    JT_ASSERT(header != NULL);
    JT_ASSERT_EQ_U64(header->value_len, 8);
    JT_ASSERT(memcmp(header->value, "a=b; c=d", 8) == 0);
    janus_pool_destroy(pool);

    JT_ASSERT_EQ_I64(
        jt_h2_request_decode(asterisk_no_authority,
                             sizeof(asterisk_no_authority) / sizeof(asterisk_no_authority[0]),
                             &request, &pool, &decoder, &error),
        0);
    JT_ASSERT_EQ_U64(request.host_len, 0);
    JT_ASSERT(request.host_present == false);
    JT_ASSERT(janus_http_headers_get_cstr(&request.headers, "host") == NULL);
    janus_pool_destroy(pool);

    JT_ASSERT_EQ_I64(jt_h2_request_decode(missing_authority,
                                          sizeof(missing_authority) / sizeof(missing_authority[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);

    JT_ASSERT_EQ_I64(jt_h2_request_decode(host_only, sizeof(host_only) / sizeof(host_only[0]),
                                          &request, &pool, &decoder, &error),
                     0);
    JT_ASSERT_EQ_U64(request.host_len, 11);
    JT_ASSERT(memcmp(request.host, "example.com", 11) == 0);
    JT_ASSERT(request.host_present);
    header = janus_http_headers_get_cstr(&request.headers, "host");
    JT_ASSERT(header != NULL);
    JT_ASSERT_EQ_U64(header->value_len, 11);
    janus_pool_destroy(pool);

    JT_ASSERT_EQ_I64(jt_h2_request_decode(connect_ok, sizeof(connect_ok) / sizeof(connect_ok[0]),
                                          &request, &pool, &decoder, &error),
                     0);
    JT_ASSERT_EQ_I64(request.method, JANUS_HTTP_METHOD_CONNECT);
    JT_ASSERT_EQ_I64(request.target_form, JANUS_HTTP_TARGET_FORM_AUTHORITY);
    JT_ASSERT_EQ_U64(request.host_len, 11);
    JT_ASSERT(memcmp(request.host, "example.com", 11) == 0);
    JT_ASSERT_EQ_U64(request.port, 443);
    JT_ASSERT_EQ_U64(request.scheme_len, 0);
    JT_ASSERT_EQ_U64(request.path_len, 0);
    janus_pool_destroy(pool);

    JT_ASSERT_EQ_I64(jt_h2_request_decode(connect_scheme,
                                          sizeof(connect_scheme) / sizeof(connect_scheme[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(connect_path,
                                          sizeof(connect_path) / sizeof(connect_path[0]), &request,
                                          &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(asterisk_ok, sizeof(asterisk_ok) / sizeof(asterisk_ok[0]),
                                          &request, &pool, &decoder, &error),
                     0);
    JT_ASSERT_EQ_I64(request.method, JANUS_HTTP_METHOD_OPTIONS);
    JT_ASSERT_EQ_I64(request.target_form, JANUS_HTTP_TARGET_FORM_ASTERISK);
    JT_ASSERT_EQ_U64(request.path_len, 1);
    JT_ASSERT(memcmp(request.path, "*", 1) == 0);
    janus_pool_destroy(pool);

    JT_ASSERT_EQ_I64(jt_h2_request_decode(asterisk_bad,
                                          sizeof(asterisk_bad) / sizeof(asterisk_bad[0]), &request,
                                          &pool, &decoder, &error),
                     -EINVAL);
    JT_ASSERT_EQ_I64(jt_h2_request_decode(whitespace_value,
                                          sizeof(whitespace_value) / sizeof(whitespace_value[0]),
                                          &request, &pool, &decoder, &error),
                     -EINVAL);
    return 0;
}
