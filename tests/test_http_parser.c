#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "http_test_util.h"

int test_http_parser_basic(void) {
    jt_http_fixture_t fixture;
    const char *request =
        "GET /hello?x=1 HTTP/1.1\r\nHost: Example.com\r\nUser-Agent: janus\r\n\r\nBODY";
    const janus_http_request_t *parsed;
    size_t consumed = 0;
    size_t header_len = strlen(request) - 4u;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, request, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    JT_ASSERT_EQ_U64(consumed, header_len);

    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT_NOT_NULL(parsed);
    JT_ASSERT_EQ_I64(parsed->method, JANUS_HTTP_METHOD_GET);
    JT_ASSERT_EQ_I64(parsed->version, JANUS_HTTP_VERSION_11);
    JT_ASSERT_EQ_I64(parsed->target_form, JANUS_HTTP_TARGET_FORM_ORIGIN);
    JT_ASSERT_STR_EQ(parsed->path, "/hello");
    JT_ASSERT_STR_EQ(parsed->query, "x=1");
    JT_ASSERT_STR_EQ(parsed->host, "example.com");
    JT_ASSERT(parsed->host_present);
    JT_ASSERT(parsed->keep_alive);
    JT_ASSERT_EQ_I64(parsed->body_mode, JANUS_HTTP_BODY_NONE);
    JT_ASSERT_EQ_U64(janus_http_headers_count(&parsed->headers), 2);
    JT_ASSERT_STR_EQ(janus_http_headers_get_cstr(&parsed->headers, "user-agent")->value, "janus");

    jt_http_fixture_destroy(&fixture);
    return 0;
}

int test_http_parser_incremental(void) {
    jt_http_fixture_t fixture;
    const char *request = "GET / HTTP/1.1\r\nHost: a\r\n\r\n";
    size_t length = strlen(request);
    size_t index;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);

    for (index = 0; index < length; index++) {
        size_t consumed = 0;
        int result = jt_http_fixture_feed(&fixture, request + index, 1, &consumed);

        JT_ASSERT_EQ_U64(consumed, 1);
        if (index + 1u == length) {
            JT_ASSERT_EQ_I64(result, JANUS_HTTP_PARSE_HEADERS_DONE);
        } else {
            JT_ASSERT_EQ_I64(result, JANUS_HTTP_PARSE_NEED_MORE);
        }
    }

    jt_http_fixture_destroy(&fixture);
    return 0;
}

int test_http_parser_framing(void) {
    jt_http_fixture_t fixture;
    const janus_http_request_t *parsed;
    const char *content_length_request =
        "POST /upload HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello";
    const char *chunked_request =
        "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n";
    const char *http10_keep_alive = "GET / HTTP/1.0\r\nConnection: keep-alive\r\n\r\n";
    const char *http10_close = "GET / HTTP/1.0\r\n\r\n";
    const char *http11_close = "GET / HTTP/1.1\r\nHost: a\r\nConnection: close\r\n\r\n";
    const char *zero_length = "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\n\r\n";
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);

    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, content_length_request, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT_EQ_I64(parsed->body_mode, JANUS_HTTP_BODY_CONTENT_LENGTH);
    JT_ASSERT_EQ_U64(parsed->content_length, 5);
    JT_ASSERT_EQ_U64(consumed, strlen(content_length_request) - 5u);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, chunked_request, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT_EQ_I64(parsed->body_mode, JANUS_HTTP_BODY_CHUNKED);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, http10_keep_alive, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT(parsed->keep_alive);
    JT_ASSERT(!parsed->host_present);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, http10_close, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT(!parsed->keep_alive);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, http11_close, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT(!parsed->keep_alive);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, zero_length, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT_EQ_I64(parsed->body_mode, JANUS_HTTP_BODY_CONTENT_LENGTH);
    JT_ASSERT_EQ_U64(parsed->content_length, 0);

    jt_http_fixture_destroy(&fixture);
    return 0;
}

int test_http_parser_absolute_connect_upgrade(void) {
    jt_http_fixture_t fixture;
    const janus_http_request_t *parsed;
    const char *absolute = "GET http://example.com/a HTTP/1.1\r\nHost: example.com\r\n\r\n";
    const char *absolute_mismatch = "GET http://example.com/a HTTP/1.1\r\nHost: other\r\n\r\n";
    const char *connect = "CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n\r\n";
    const char *connect_body = "CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\n"
                               "Content-Length: 1\r\n\r\nx";
    const char *upgrade = "GET /ws HTTP/1.1\r\nHost: a\r\nConnection: Upgrade\r\n"
                          "Upgrade: websocket\r\n\r\n";
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);

    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, absolute, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT_EQ_I64(parsed->target_form, JANUS_HTTP_TARGET_FORM_ABSOLUTE);
    JT_ASSERT_STR_EQ(parsed->host, "example.com");
    JT_ASSERT_STR_EQ(parsed->path, "/a");

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, absolute_mismatch, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, connect, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT_EQ_I64(parsed->method, JANUS_HTTP_METHOD_CONNECT);
    JT_ASSERT_EQ_I64(parsed->target_form, JANUS_HTTP_TARGET_FORM_AUTHORITY);
    JT_ASSERT_STR_EQ(parsed->host, "example.com");
    JT_ASSERT_EQ_U64(parsed->port, 443);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, connect_body, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, upgrade, &consumed),
                     JANUS_HTTP_PARSE_HEADERS_DONE);
    parsed = janus_http_parser_request(&fixture.parser);
    JT_ASSERT(parsed->upgrade_requested);
    JT_ASSERT_STR_EQ(parsed->upgrade, "websocket");
    JT_ASSERT(parsed->keep_alive);

    jt_http_fixture_destroy(&fixture);
    return 0;
}

int test_http_parser_errors(void) {
    jt_http_fixture_t fixture;
    const char *duplicate_host = "GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n";
    const char *duplicate_content_length =
        "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\n";
    const char *cl_te = "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\n"
                        "Transfer-Encoding: chunked\r\n\r\n";
    const char *te_not_chunked = "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip\r\n\r\n";
    const char *te_http10 = "POST / HTTP/1.0\r\nTransfer-Encoding: chunked\r\n\r\n";
    const char *missing_host = "GET / HTTP/1.1\r\n\r\n";
    const char *obs_fold = "GET / HTTP/1.1\r\nHost: a\r\nX-Test: a\r\n b\r\n\r\n";
    const char *bare_lf = "GET / HTTP/1.1\nHost: a\n\n";
    const char *space_before_colon = "GET / HTTP/1.1\r\nHost : a\r\n\r\n";
    const char *bad_version = "GET / HTTP/2.0\r\nHost: a\r\n\r\n";
    const char *close_and_upgrade = "GET / HTTP/1.1\r\nHost: a\r\n"
                                    "Connection: close, Upgrade\r\nUpgrade: websocket\r\n\r\n";
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);

    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, duplicate_host, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, duplicate_content_length, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, cl_te, &consumed), JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, te_not_chunked, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 501);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, te_http10, &consumed), JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, missing_host, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, obs_fold, &consumed), JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, bare_lf, &consumed), JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, space_before_colon, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, bad_version, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 505);

    jt_http_fixture_reset(&fixture);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, close_and_upgrade, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_destroy(&fixture);
    return 0;
}

int test_http_parser_limits(void) {
    jt_http_fixture_t fixture;
    janus_http_limits_t limits;
    const char *long_request_line = "GET /aaaaaaaa HTTP/1.1\r\nHost: a\r\n\r\n";
    const char *long_header = "GET / HTTP/1.1\r\nHost: a\r\nX-Long: aaaaaaaaaa\r\n\r\n";
    const char *many_headers = "GET / HTTP/1.1\r\nHost: a\r\nX-A: 1\r\nX-B: 2\r\n\r\n";
    const char *large_headers = "GET / HTTP/1.1\r\nHost: a\r\nX-A: 1234567890\r\n\r\n";
    const char *long_method = "ABCDEF / HTTP/1.1\r\nHost: a\r\n\r\n";
    const char *large_body = "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello";
    size_t consumed = 0;

    janus_http_limits_defaults(&limits);
    limits.max_request_line = 16;
    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, &limits), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, long_request_line, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 414);
    jt_http_fixture_destroy(&fixture);

    janus_http_limits_defaults(&limits);
    limits.max_header_line = 12;
    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, &limits), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, long_header, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 431);
    jt_http_fixture_destroy(&fixture);

    janus_http_limits_defaults(&limits);
    limits.max_header_count = 1;
    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, &limits), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, many_headers, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 431);
    jt_http_fixture_destroy(&fixture);

    janus_http_limits_defaults(&limits);
    limits.max_header_bytes = 20;
    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, &limits), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, large_headers, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 431);
    jt_http_fixture_destroy(&fixture);

    janus_http_limits_defaults(&limits);
    limits.max_method_length = 2;
    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, &limits), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, long_method, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);
    jt_http_fixture_destroy(&fixture);

    janus_http_limits_defaults(&limits);
    limits.max_body_bytes = 4;
    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, &limits), 0);
    JT_ASSERT_EQ_I64(jt_http_fixture_parse(&fixture, large_body, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 413);
    jt_http_fixture_destroy(&fixture);

    return 0;
}
