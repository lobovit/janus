#include "janus_test.h"
#include "tests.h"

#include <stdint.h>
#include <string.h>

#include "janus/core/mem_pool.h"

int test_mem_pool_basic(void) {
    janus_pool_t *pool;
    unsigned char *small;
    char *text;

    pool = janus_pool_create(0);
    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT(janus_pool_block_size(pool) >= (size_t)JANUS_POOL_MIN_BLOCK_SIZE);

    small = (unsigned char *)janus_pool_alloc(pool, 16);
    JT_ASSERT_NOT_NULL(small);
    JT_ASSERT(((uintptr_t)small % _Alignof(max_align_t)) == 0);
    memset(small, 0xab, 16);
    JT_ASSERT_EQ_I64(small[0], 0xab);

    text = janus_pool_strdup(pool, "janus");
    JT_ASSERT_NOT_NULL(text);
    JT_ASSERT_STR_EQ(text, "janus");

    JT_ASSERT(janus_pool_bytes_allocated(pool) >= 22);
    JT_ASSERT_EQ_I64(janus_pool_alloc(pool, 0), 0);

    janus_pool_destroy(pool);
    return 0;
}

int test_mem_pool_large(void) {
    janus_pool_t *pool;
    unsigned char *big;
    size_t size;

    pool = janus_pool_create(4096);
    JT_ASSERT_NOT_NULL(pool);

    size = janus_pool_block_size(pool) * 4u;
    big = (unsigned char *)janus_pool_alloc(pool, size);
    JT_ASSERT_NOT_NULL(big);
    JT_ASSERT(((uintptr_t)big % _Alignof(max_align_t)) == 0);

    memset(big, 0x5a, size);
    JT_ASSERT_EQ_I64(big[size - 1u], 0x5a);

    janus_pool_destroy(pool);
    return 0;
}

int test_mem_pool_calloc_overflow(void) {
    janus_pool_t *pool;
    unsigned char *zeroed;
    int index;

    pool = janus_pool_create(0);
    JT_ASSERT_NOT_NULL(pool);

    JT_ASSERT_NULL(janus_pool_calloc(pool, SIZE_MAX / 2u + 1u, 2u));

    zeroed = (unsigned char *)janus_pool_calloc(pool, 8u, 4u);
    JT_ASSERT_NOT_NULL(zeroed);
    for (index = 0; index < 32; index++) {
        JT_ASSERT_EQ_I64(zeroed[index], 0);
    }

    janus_pool_destroy(pool);
    return 0;
}

int test_mem_pool_memalign(void) {
    janus_pool_t *pool;
    void *aligned;

    pool = janus_pool_create(0);
    JT_ASSERT_NOT_NULL(pool);

    aligned = janus_pool_memalign(pool, 64, 100);
    JT_ASSERT_NOT_NULL(aligned);
    JT_ASSERT(((uintptr_t)aligned % 64u) == 0);
    JT_ASSERT_NULL(janus_pool_memalign(pool, 3, 10));
    JT_ASSERT_NULL(janus_pool_memalign(pool, 0, 10));

    janus_pool_destroy(pool);
    return 0;
}

int test_mem_pool_reset(void) {
    janus_pool_t *pool;
    void *again;

    pool = janus_pool_create(0);
    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_NOT_NULL(janus_pool_alloc(pool, 100));
    JT_ASSERT_NOT_NULL(janus_pool_alloc(pool, janus_pool_block_size(pool) * 3u));
    JT_ASSERT(janus_pool_bytes_allocated(pool) > 0);

    janus_pool_reset(pool);
    JT_ASSERT_EQ_U64(janus_pool_bytes_allocated(pool), 0);

    again = janus_pool_alloc(pool, 32);
    JT_ASSERT_NOT_NULL(again);

    janus_pool_destroy(pool);
    return 0;
}
