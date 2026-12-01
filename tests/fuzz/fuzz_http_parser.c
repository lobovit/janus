#include <stddef.h>
#include <stdint.h>

#include "janus/core/mem_pool.h"
#include "janus/http/limits.h"
#include "janus/http/parser.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    janus_pool_t *pool;
    janus_http_parser_t parser;
    janus_http_limits_t limits;
    size_t consumed = 0;

    if (data == NULL && size != 0) {
        return 0;
    }

    pool = janus_pool_create(0);
    if (pool == NULL) {
        return 0;
    }

    janus_http_limits_defaults(&limits);
    if (janus_http_parser_init(&parser, pool, &limits) != 0) {
        janus_pool_destroy(pool);
        return 0;
    }

    (void)janus_http_parser_execute(&parser, (const char *)data, size, &consumed);
    (void)consumed;

    janus_http_parser_destroy(&parser);
    janus_pool_destroy(pool);
    return 0;
}
