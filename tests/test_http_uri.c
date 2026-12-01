#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/core/mem_pool.h"
#include "janus/http/limits.h"
#include "janus/http/uri.h"

int test_http_uri_origin(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_uri_t uri;
    janus_error_t err;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/hello", 6, JANUS_HTTP_METHOD_GET, &limits, pool, &err), 0);
    JT_ASSERT_EQ_I64(uri.form, JANUS_HTTP_TARGET_FORM_ORIGIN);
    JT_ASSERT_STR_EQ(uri.path, "/hello");
    JT_ASSERT_EQ_U64(uri.query_len, 0);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a/./b/../c", 11, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        0);
    JT_ASSERT_STR_EQ(uri.path, "/a/c");

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "//a///b", 7, JANUS_HTTP_METHOD_GET, &limits, pool, &err), 0);
    JT_ASSERT_STR_EQ(uri.path, "/a/b");

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a%2fb", 6, JANUS_HTTP_METHOD_GET, &limits, pool, &err), 0);
    JT_ASSERT_STR_EQ(uri.path, "/a/b");

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/p?q=%2e%2e", 11, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        0);
    JT_ASSERT_STR_EQ(uri.path, "/p");
    JT_ASSERT_STR_EQ(uri.query, "q=%2e%2e");
    JT_ASSERT_EQ_U64(uri.query_len, 8);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "*", 1, JANUS_HTTP_METHOD_OPTIONS, &limits, pool, &err), 0);
    JT_ASSERT_EQ_I64(uri.form, JANUS_HTTP_TARGET_FORM_ASTERISK);
    JT_ASSERT_STR_EQ(uri.path, "*");

    janus_pool_destroy(pool);
    return 0;
}

int test_http_uri_errors(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_uri_t uri;
    janus_error_t err;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a/../..", 8, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/%2e%2e/x", 9, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a%00b", 6, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a%5cb", 6, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a%zz", 5, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a#b", 4, JANUS_HTTP_METHOD_GET, &limits, pool, &err), -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/a b", 4, JANUS_HTTP_METHOD_GET, &limits, pool, &err), -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_uri_parse(&uri, "*", 1, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
                     -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_uri_parse(&uri, "example.com:443", 15, JANUS_HTTP_METHOD_GET,
                                          &limits, pool, &err),
                     -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_uri_parse(&uri, "example.com", 11, JANUS_HTTP_METHOD_CONNECT,
                                          &limits, pool, &err),
                     -EINVAL);
    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/p?q=%zz", 8, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        -EINVAL);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_uri_absolute(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_uri_t uri;
    janus_error_t err;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(janus_http_uri_parse(&uri, "http://Example.COM:8080/a?b=1", 29,
                                          JANUS_HTTP_METHOD_GET, &limits, pool, &err),
                     0);
    JT_ASSERT_EQ_I64(uri.form, JANUS_HTTP_TARGET_FORM_ABSOLUTE);
    JT_ASSERT_STR_EQ(uri.scheme, "http");
    JT_ASSERT_STR_EQ(uri.host, "example.com");
    JT_ASSERT_EQ_U64(uri.port, 8080);
    JT_ASSERT(uri.has_port);
    JT_ASSERT_STR_EQ(uri.path, "/a");
    JT_ASSERT_STR_EQ(uri.query, "b=1");

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "https://host", 12, JANUS_HTTP_METHOD_GET, &limits, pool, &err),
        0);
    JT_ASSERT_STR_EQ(uri.scheme, "https");
    JT_ASSERT_STR_EQ(uri.host, "host");
    JT_ASSERT_STR_EQ(uri.path, "/");
    JT_ASSERT(!uri.has_port);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_uri_parse(&uri, "http://[::1]:8080/", 18, JANUS_HTTP_METHOD_GET,
                                          &limits, pool, &err),
                     0);
    JT_ASSERT_STR_EQ(uri.host, "[::1]");
    JT_ASSERT_EQ_U64(uri.port, 8080);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_uri_parse(&uri, "example.com:443", 15, JANUS_HTTP_METHOD_CONNECT,
                                          &limits, pool, &err),
                     0);
    JT_ASSERT_EQ_I64(uri.form, JANUS_HTTP_TARGET_FORM_AUTHORITY);
    JT_ASSERT_STR_EQ(uri.host, "example.com");
    JT_ASSERT_EQ_U64(uri.port, 443);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_uri_limits_and_merge(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_http_uri_t uri;
    janus_error_t err;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    limits.merge_slashes = false;
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "//a//b", 6, JANUS_HTTP_METHOD_GET, &limits, pool, &err), 0);
    JT_ASSERT_STR_EQ(uri.path, "//a//b");

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "//a//", 5, JANUS_HTTP_METHOD_GET, &limits, pool, &err), 0);
    JT_ASSERT_STR_EQ(uri.path, "//a//");

    janus_pool_reset(pool);
    janus_http_limits_defaults(&limits);
    limits.max_uri_length = 3;
    JT_ASSERT_EQ_I64(
        janus_http_uri_parse(&uri, "/abc", 4, JANUS_HTTP_METHOD_GET, &limits, pool, &err), -E2BIG);

    janus_pool_destroy(pool);
    return 0;
}

int test_http_validate_host(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_http_limits_t limits;
    janus_error_t err;
    const char *host;
    size_t host_len;
    uint16_t port;
    bool has_port;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_limits_defaults(&limits);

    JT_ASSERT_EQ_I64(janus_http_validate_host("EXAMPLE.com:80", 14, &limits, pool, &host, &host_len,
                                              &port, &has_port, &err),
                     0);
    JT_ASSERT_STR_EQ(host, "example.com");
    JT_ASSERT_EQ_U64(host_len, 11);
    JT_ASSERT(has_port);
    JT_ASSERT_EQ_U64(port, 80);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_validate_host("[::A]:443", 9, &limits, pool, &host, &host_len,
                                              &port, &has_port, &err),
                     0);
    JT_ASSERT_STR_EQ(host, "[::a]");
    JT_ASSERT_EQ_U64(port, 443);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(janus_http_validate_host("host.", 5, &limits, pool, &host, &host_len, &port,
                                              &has_port, &err),
                     0);
    JT_ASSERT_STR_EQ(host, "host.");

    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("a..b", 4, &limits, pool, &host, &host_len, &port, &has_port,
                                       &err) != 0);
    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("bad host", 8, &limits, pool, &host, &host_len, &port,
                                       &has_port, &err) != 0);
    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("user@host", 9, &limits, pool, &host, &host_len, &port,
                                       &has_port, &err) != 0);
    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("[zz::1]", 7, &limits, pool, &host, &host_len, &port,
                                       &has_port, &err) != 0);
    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("host:0", 6, &limits, pool, &host, &host_len, &port,
                                       &has_port, &err) != 0);
    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("host:70000", 10, &limits, pool, &host, &host_len, &port,
                                       &has_port, &err) != 0);
    janus_pool_reset(pool);
    JT_ASSERT(janus_http_validate_host("host:-1", 7, &limits, pool, &host, &host_len, &port,
                                       &has_port, &err) != 0);
    janus_pool_reset(pool);
    limits.max_host_length = 5;
    JT_ASSERT_EQ_I64(janus_http_validate_host("longhost", 8, &limits, pool, &host, &host_len, &port,
                                              &has_port, &err),
                     -E2BIG);

    janus_pool_destroy(pool);
    return 0;
}
