#include "http_test_util.h"

#include <errno.h>
#include <string.h>

int jt_http_fixture_init(jt_http_fixture_t *fixture, const janus_http_limits_t *limits) {
    janus_http_limits_t defaults;

    if (fixture == NULL) {
        return -EINVAL;
    }

    if (limits == NULL) {
        janus_http_limits_defaults(&defaults);
        limits = &defaults;
    }

    fixture->pool = janus_pool_create(0);
    if (fixture->pool == NULL) {
        return -ENOMEM;
    }

    if (janus_http_parser_init(&fixture->parser, fixture->pool, limits) != 0) {
        janus_pool_destroy(fixture->pool);
        fixture->pool = NULL;
        return -ENOMEM;
    }

    return 0;
}

void jt_http_fixture_destroy(jt_http_fixture_t *fixture) {
    if (fixture == NULL) {
        return;
    }
    janus_http_parser_destroy(&fixture->parser);
    janus_pool_destroy(fixture->pool);
    fixture->pool = NULL;
}

void jt_http_fixture_reset(jt_http_fixture_t *fixture) {
    if (fixture == NULL) {
        return;
    }
    janus_pool_reset(fixture->pool);
    janus_http_parser_reset(&fixture->parser);
}

int jt_http_fixture_feed(jt_http_fixture_t *fixture, const char *data, size_t length,
                         size_t *consumed) {
    if (fixture == NULL) {
        return -EINVAL;
    }
    return janus_http_parser_execute(&fixture->parser, data, length, consumed);
}

int jt_http_fixture_parse(jt_http_fixture_t *fixture, const char *request, size_t *consumed) {
    if (fixture == NULL || request == NULL) {
        return -EINVAL;
    }
    return jt_http_fixture_feed(fixture, request, strlen(request), consumed);
}
