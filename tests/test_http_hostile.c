#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "http_test_util.h"

typedef struct jt_hostile_case {
    const char *name;
    const char *request;
    int status;
} jt_hostile_case_t;

int test_http_hostile_table(void) {
    static const jt_hostile_case_t cases[] = {
        {"duplicate host", "GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n", 400},
        {"duplicate content-length",
         "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\n", 400},
        {"content-length and transfer-encoding",
         "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n",
         400},
        {"transfer-encoding not chunked",
         "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip, chunked\r\n\r\n", 501},
        {"transfer-encoding http/1.0", "POST / HTTP/1.0\r\nTransfer-Encoding: chunked\r\n\r\n",
         400},
        {"missing host", "GET / HTTP/1.1\r\n\r\n", 400},
        {"obs-fold", "GET / HTTP/1.1\r\nHost: a\r\nX: a\r\n b\r\n\r\n", 400},
        {"bare lf", "GET / HTTP/1.1\nHost: a\n\n", 400},
        {"space before colon", "GET / HTTP/1.1\r\nHost : a\r\n\r\n", 400},
        {"tab in header name", "GET / HTTP/1.1\r\nHo\tst: a\r\n\r\n", 400},
        {"empty header name", "GET / HTTP/1.1\r\n: a\r\n\r\n", 400},
        {"header without colon", "GET / HTTP/1.1\r\nHost a\r\n\r\n", 400},
        {"host userinfo", "GET / HTTP/1.1\r\nHost: user@host\r\n\r\n", 400},
        {"absolute host mismatch", "GET http://a/ HTTP/1.1\r\nHost: b\r\n\r\n", 400},
        {"path escapes root", "GET /a/../../b HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"encoded traversal", "GET /%2e%2e/etc HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"encoded nul", "GET /a%00b HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"encoded backslash", "GET /a%5cb HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"invalid percent", "GET /a%zz HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"fragment", "GET /a#b HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"asterisk on get", "GET * HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"authority form on get", "GET example.com:80 HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"connect without port", "CONNECT example.com HTTP/1.1\r\nHost: example.com\r\n\r\n", 400},
        {"connect with body",
         "CONNECT example.com:443 HTTP/1.1\r\nHost: example.com:443\r\nContent-Length: 1\r\n\r\nx",
         400},
        {"connection close and upgrade",
         "GET / HTTP/1.1\r\nHost: a\r\nConnection: close, Upgrade\r\nUpgrade: websocket\r\n\r\n",
         400},
        {"unsupported version", "GET / HTTP/2.0\r\nHost: a\r\n\r\n", 505},
        {"http/0.9", "GET / HTTP/0.9\r\nHost: a\r\n\r\n", 505},
        {"content-length plus sign", "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: +5\r\n\r\n",
         400},
        {"content-length list", "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5, 5\r\n\r\n", 400},
        {"content-length overflow",
         "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 999999999999999999999\r\n\r\n", 400},
        {"control in header value",
         "GET / HTTP/1.1\r\nHost: a\r\nX: a"
         "\x01"
         "b\r\n\r\n",
         400},
        {"high byte in target",
         "GET /a"
         "\x80"
         "b HTTP/1.1\r\nHost: a\r\n\r\n",
         400},
        {"double space request line", "GET  / HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"tab separator request line", "GET\t/ HTTP/1.1\r\nHost: a\r\n\r\n", 400},
        {"trailing connection comma", "GET / HTTP/1.1\r\nHost: a\r\nConnection: close,\r\n\r\n",
         400},
        {"bad expect token",
         "POST / HTTP/1.1\r\nHost: a\r\nExpect: 100 continue\r\n"
         "Content-Length: 0\r\n\r\n",
         400},
    };
    jt_http_fixture_t fixture;
    size_t index;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);

    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
        size_t consumed = 0;
        int result = jt_http_fixture_parse(&fixture, cases[index].request, &consumed);

        if (result != JANUS_HTTP_PARSE_ERROR ||
            janus_http_parser_error_status(&fixture.parser) != cases[index].status) {
            (void)fprintf(stderr, "  hostile case failed: %s\n", cases[index].name);
            JT_ASSERT_EQ_I64(result, JANUS_HTTP_PARSE_ERROR);
            JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), cases[index].status);
        }
        jt_http_fixture_reset(&fixture);
    }

    jt_http_fixture_destroy(&fixture);
    return 0;
}

int test_http_hostile_nul(void) {
    jt_http_fixture_t fixture;
    const char nul_target[] = "GET /a\0b HTTP/1.1\r\nHost: a\r\n\r\n";
    const char nul_name[] = "GET / HTTP/1.1\r\nHo\0st: a\r\n\r\n";
    const char nul_value[] = "GET / HTTP/1.1\r\nHost: a\r\nX: a\0b\r\n\r\n";
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(jt_http_fixture_init(&fixture, NULL), 0);

    JT_ASSERT_EQ_I64(jt_http_fixture_feed(&fixture, nul_target, sizeof(nul_target) - 1u, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);
    jt_http_fixture_reset(&fixture);

    JT_ASSERT_EQ_I64(jt_http_fixture_feed(&fixture, nul_name, sizeof(nul_name) - 1u, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);
    jt_http_fixture_reset(&fixture);

    JT_ASSERT_EQ_I64(jt_http_fixture_feed(&fixture, nul_value, sizeof(nul_value) - 1u, &consumed),
                     JANUS_HTTP_PARSE_ERROR);
    JT_ASSERT_EQ_I64(janus_http_parser_error_status(&fixture.parser), 400);

    jt_http_fixture_destroy(&fixture);
    return 0;
}
