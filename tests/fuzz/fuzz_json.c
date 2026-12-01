#include <stddef.h>
#include <stdint.h>

#include "janus/config/json.h"
#include "janus/core/mem_pool.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    janus_pool_t *pool;
    janus_json_limits_t limits;
    janus_json_value_t *value = NULL;

    if (data == NULL && size != 0) {
        return 0;
    }

    pool = janus_pool_create(0);
    if (pool == NULL) {
        return 0;
    }

    janus_json_limits_defaults(&limits);
    limits.max_bytes = 256u * 1024u;
    limits.max_string = 64u * 1024u;
    limits.max_values = 10000;

    (void)janus_json_parse(pool, (const char *)data, size, &limits, &value, NULL);
    janus_pool_destroy(pool);
    return 0;
}
