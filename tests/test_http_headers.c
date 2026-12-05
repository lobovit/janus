#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/core/mem_pool.h"
#include "janus/http/headers.h"

int test_http_headers_basic(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_headers_t headers;
    const janus_http_header_t *entry;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_headers_init(&headers, pool);

    JT_ASSERT_EQ_I64(janus_http_headers_add(&headers, "Host", 4, "Example.COM", 11), 0);
    JT_ASSERT_EQ_U64(janus_http_headers_count(&headers), 1);
    JT_ASSERT_EQ_U64(janus_http_headers_bytes(&headers), 15);

    entry = janus_http_headers_get_cstr(&headers, "host");
    JT_ASSERT_NOT_NULL(entry);
    JT_ASSERT_STR_EQ(entry->value, "Example.COM");
    JT_ASSERT_NOT_NULL(janus_http_headers_get_cstr(&headers, "HOST"));

    janus_http_headers_clear(&headers);
    JT_ASSERT_EQ_U64(janus_http_headers_count(&headers), 0);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_headers_validation(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_headers_t headers;
    const char invalid_value[] = {'a', '\n', 'b'};
    const char nul_value[] = {'a', '\0', 'b'};

    JT_ASSERT_NOT_NULL(pool);
    janus_http_headers_init(&headers, pool);

    JT_ASSERT_EQ_I64(janus_http_headers_add(&headers, "Bad Name", 8, "x", 1), -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_headers_add(&headers, "X-Test", 6, "bad\r\nvalue", 10), -EINVAL);
    JT_ASSERT_EQ_I64(
        janus_http_headers_add(&headers, "X-Test", 6, invalid_value, sizeof(invalid_value)),
        -EINVAL);
    JT_ASSERT_EQ_I64(janus_http_headers_add(&headers, "X-Test", 6, nul_value, sizeof(nul_value)),
                     -EINVAL);
    JT_ASSERT_EQ_U64(janus_http_headers_count(&headers), 0);

    JT_ASSERT(!janus_http_header_name_valid("X_Test", 6, false));
    JT_ASSERT(janus_http_header_name_valid("X_Test", 6, true));
    JT_ASSERT(!janus_http_header_name_valid("X Test", 6, true));
    JT_ASSERT(janus_http_header_value_valid("a\tb", 3));
    JT_ASSERT(janus_http_header_value_valid("a b", 3));
    JT_ASSERT(!janus_http_header_value_valid("a\x01b", 3));
    JT_ASSERT(!janus_http_header_value_valid(" leading", 8));
    JT_ASSERT(!janus_http_header_value_valid("trailing ", 9));
    JT_ASSERT(!janus_http_header_value_valid("\tvalue", 6));
    JT_ASSERT(!janus_http_header_value_valid("value\t", 6));
    JT_ASSERT(!janus_http_header_value_valid("a\x7f"
                                             "b",
                                             3));

    janus_pool_destroy(pool);
    return 0;
}

int test_http_headers_tokens(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_headers_t headers;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_headers_init(&headers, pool);

    JT_ASSERT_EQ_I64(janus_http_headers_add(&headers, "Connection", 10, "keep-alive, Upgrade", 19),
                     0);
    JT_ASSERT(janus_http_token_list_valid("close, keep-alive", 17));
    JT_ASSERT(janus_http_token_list_valid("Upgrade", 7));
    JT_ASSERT(!janus_http_token_list_valid("close,", 6));
    JT_ASSERT(!janus_http_token_list_valid("", 0));
    JT_ASSERT(!janus_http_token_list_valid("bad token", 9));
    JT_ASSERT(janus_http_token_list_contains("keep-alive, Upgrade", 19, "upgrade"));
    JT_ASSERT(!janus_http_token_list_contains("keep-alive", 10, "upgrade"));
    JT_ASSERT(janus_http_headers_contains_token(&headers, "connection", 10, "upgrade"));
    JT_ASSERT(janus_http_headers_contains_token(&headers, "CONNECTION", 10, "keep-alive"));

    janus_pool_destroy(pool);
    return 0;
}
