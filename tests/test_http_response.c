#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/response.h"

static bool jt_buffer_contains(const janus_buffer_t *buffer, const char *needle) {
    size_t needle_len = strlen(needle);
    const unsigned char *data;
    size_t length;
    size_t index;

    if (needle_len == 0) {
        return true;
    }

    data = janus_buffer_const_data(buffer);
    length = janus_buffer_length(buffer);
    if (data == NULL || length < needle_len) {
        return false;
    }

    for (index = 0; index + needle_len <= length; index++) {
        if (memcmp(data + index, needle, needle_len) == 0) {
            return true;
        }
    }
    return false;
}

int test_http_response_content_length(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_buffer_t output;
    janus_http_response_t response;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);

    JT_ASSERT_EQ_I64(janus_http_response_set_status(&response, 200), 0);
    JT_ASSERT_EQ_I64(
        janus_http_response_add_header(&response, "Content-Type", 12, "text/plain", 10), 0);
    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_send_headers(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "hello", 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_end(&response), 0);

    JT_ASSERT(jt_buffer_contains(&output, "HTTP/1.1 200 OK\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "Content-Length: 5\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "Content-Type: text/plain\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "hello"));
    JT_ASSERT(!jt_buffer_contains(&output, "Connection: close"));

    janus_buffer_free(&output);
    janus_pool_destroy(pool);
    return 0;
}

int test_http_response_chunked(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_buffer_t output;
    janus_http_response_t response;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);

    JT_ASSERT_EQ_I64(janus_http_response_use_chunked(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_send_headers(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "hello", 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_end(&response), 0);

    JT_ASSERT(jt_buffer_contains(&output, "Transfer-Encoding: chunked\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "5\r\nhello\r\n0\r\n\r\n"));

    janus_buffer_free(&output);
    janus_pool_destroy(pool);
    return 0;
}

int test_http_response_head_and_204(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_buffer_t output;
    janus_http_response_t response;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, true), 0);

    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_send_headers(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "hello", 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_end(&response), 0);
    JT_ASSERT(jt_buffer_contains(&output, "Content-Length: 5\r\n"));
    JT_ASSERT(!jt_buffer_contains(&output, "hello"));

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);
    JT_ASSERT_EQ_I64(janus_http_response_set_status(&response, 204), 0);
    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_send_headers(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "hello", 5), 0);
    JT_ASSERT_EQ_I64(janus_http_response_end(&response), 0);
    JT_ASSERT(!jt_buffer_contains(&output, "Content-Length"));
    JT_ASSERT(!jt_buffer_contains(&output, "hello"));

    janus_buffer_free(&output);
    janus_pool_destroy(pool);
    return 0;
}

int test_http_response_errors(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_buffer_t output;
    janus_http_response_t response;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);

    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);
    JT_ASSERT_EQ_I64(janus_http_response_add_header(&response, "Content-Length", 14, "1", 1),
                     -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_response_add_header(&response, "X-Test", 6, "a\r\nb", 4), -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_response_add_header(&response, "X-Test", 6, " leading", 8),
                     -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_response_add_header(&response, "X-Test", 6, "trailing ", 9),
                     -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_response_set_status(&response, 100), -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_response_set_status(&response, 600), -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "x", 1), -EINVAL);

    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 2), 0);
    JT_ASSERT_EQ_I64(janus_http_response_use_chunked(&response), -EINVAL);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);
    JT_ASSERT_EQ_I64(janus_http_response_use_chunked(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 2), -EINVAL);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_10, true, false), 0);
    JT_ASSERT_EQ_I64(janus_http_response_use_chunked(&response), -EINVAL);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);
    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 2), 0);
    JT_ASSERT_EQ_I64(janus_http_response_send_headers(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "abc", 3), -EINVAL);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_http_response_init(&response, &output, pool, JANUS_HTTP_VERSION_11, true, false), 0);
    JT_ASSERT_EQ_I64(janus_http_response_set_content_length(&response, 2), 0);
    JT_ASSERT_EQ_I64(janus_http_response_send_headers(&response), 0);
    JT_ASSERT_EQ_I64(janus_http_response_write(&response, "a", 1), 0);
    JT_ASSERT_EQ_I64(janus_http_response_end(&response), -EINVAL);

    janus_buffer_free(&output);
    janus_pool_destroy(pool);
    return 0;
}

int test_http_response_error_page(void) {
    janus_buffer_t output;

    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);
    JT_ASSERT_EQ_I64(
        janus_http_build_error_response(&output, 400, JANUS_HTTP_VERSION_11, false, false), 0);
    JT_ASSERT(jt_buffer_contains(&output, "HTTP/1.1 400 Bad Request\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "Content-Length: 16\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "Connection: close\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "400 Bad Request\n"));

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(
        janus_http_build_error_response(&output, 400, JANUS_HTTP_VERSION_10, true, true), 0);
    JT_ASSERT(jt_buffer_contains(&output, "HTTP/1.0 400 Bad Request\r\n"));
    JT_ASSERT(jt_buffer_contains(&output, "Connection: keep-alive\r\n"));
    JT_ASSERT(!jt_buffer_contains(&output, "Request\n"));

    janus_buffer_free(&output);
    return 0;
}
