#ifndef JANUS_TESTS_HTTP_TEST_UTIL_H
#define JANUS_TESTS_HTTP_TEST_UTIL_H

#include <stddef.h>

#include "janus/core/mem_pool.h"
#include "janus/http/parser.h"

typedef struct jt_http_fixture {
    janus_pool_t *pool;
    janus_http_parser_t parser;
} jt_http_fixture_t;

int jt_http_fixture_init(jt_http_fixture_t *fixture, const janus_http_limits_t *limits);
void jt_http_fixture_destroy(jt_http_fixture_t *fixture);
void jt_http_fixture_reset(jt_http_fixture_t *fixture);
int jt_http_fixture_feed(jt_http_fixture_t *fixture, const char *data, size_t length,
                         size_t *consumed);
int jt_http_fixture_parse(jt_http_fixture_t *fixture, const char *request, size_t *consumed);

#endif /* JANUS_TESTS_HTTP_TEST_UTIL_H */
