/*
 * mem_pool.h - Arena allocator for per-request and long-lived state.
 *
 * Pools trade individual frees for bulk release. A worker uses a long-lived
 * pool for configuration and a per-request pool that is reset as soon as the
 * request ends, which keeps the hot path free of malloc/free churn.
 */
#ifndef JANUS_CORE_MEM_POOL_H
#define JANUS_CORE_MEM_POOL_H

#include <stddef.h>

enum {
    JANUS_POOL_DEFAULT_BLOCK_SIZE = 16 * 1024,
    JANUS_POOL_MIN_BLOCK_SIZE = 4 * 1024,
};

typedef struct janus_pool janus_pool_t;

/**
 * janus_pool_create - Create a pool with the given block capacity.
 * @block_size: requested block size; 0 selects the default.
 *
 * Return: pool on success, NULL on allocation failure.
 */
janus_pool_t *janus_pool_create(size_t block_size);

/**
 * janus_pool_destroy - Release every block and large allocation.
 * @pool: pool (may be NULL).
 */
void janus_pool_destroy(janus_pool_t *pool);

/**
 * janus_pool_reset - Release all allocations but keep one reusable block.
 * @pool: pool (may be NULL).
 */
void janus_pool_reset(janus_pool_t *pool);

/**
 * janus_pool_alloc - Allocate @size bytes with max_align_t alignment.
 * @pool: pool (must not be NULL).
 * @size: number of bytes; 0 returns NULL.
 *
 * Return: aligned pointer on success, NULL on failure.
 */
void *janus_pool_alloc(janus_pool_t *pool, size_t size);

/**
 * janus_pool_calloc - Allocate zero-initialized storage with overflow checks.
 * @pool: pool (must not be NULL).
 * @count: element count.
 * @size: element size.
 *
 * Return: zeroed pointer on success, NULL on failure or overflow.
 */
void *janus_pool_calloc(janus_pool_t *pool, size_t count, size_t size);

/**
 * janus_pool_memalign - Allocate with a power-of-two alignment.
 * @pool: pool (must not be NULL).
 * @alignment: power-of-two alignment.
 * @size: number of bytes.
 *
 * Return: aligned pointer on success, NULL on invalid alignment or failure.
 */
void *janus_pool_memalign(janus_pool_t *pool, size_t alignment, size_t size);

/**
 * janus_pool_strdup - Copy a NUL-terminated string into the pool.
 * @pool: pool (must not be NULL).
 * @text: source string (must not be NULL).
 *
 * Return: copy on success, NULL on failure.
 */
char *janus_pool_strdup(janus_pool_t *pool, const char *text);

size_t janus_pool_bytes_allocated(const janus_pool_t *pool);
size_t janus_pool_block_size(const janus_pool_t *pool);

#endif /* JANUS_CORE_MEM_POOL_H */
