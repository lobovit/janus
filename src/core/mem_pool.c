#include "janus/core/mem_pool.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct janus_pool_block {
    struct janus_pool_block *next;
    unsigned char *data;
    unsigned char *pos;
    unsigned char *end;
    size_t size;
} janus_pool_block_t;

typedef struct janus_pool_large {
    struct janus_pool_large *next;
    void *raw;
    void *data;
    size_t size;
} janus_pool_large_t;

struct janus_pool {
    janus_pool_block_t *blocks;
    janus_pool_block_t *current;
    janus_pool_large_t *large;
    size_t block_size;
    size_t bytes_allocated;
};

static size_t janus_pool_alignment(void) {
    return _Alignof(max_align_t);
}

static bool janus_pool_align_address(uintptr_t address, size_t alignment, uintptr_t *out) {
    uintptr_t mask;

    if (alignment == 0 || (alignment & (alignment - 1u)) != 0) {
        return false;
    }

    mask = (uintptr_t)alignment - 1u;
    if (address > UINTPTR_MAX - mask) {
        return false;
    }

    *out = (address + mask) & ~mask;
    return true;
}

static janus_pool_block_t *janus_pool_block_create(size_t size) {
    size_t alignment = janus_pool_alignment();
    size_t total;
    janus_pool_block_t *block;
    uintptr_t aligned;

    if (size > SIZE_MAX - sizeof(janus_pool_block_t) - (alignment - 1u)) {
        return NULL;
    }

    total = sizeof(janus_pool_block_t) + size + (alignment - 1u);
    block = (janus_pool_block_t *)malloc(total);
    if (block == NULL) {
        return NULL;
    }

    if (!janus_pool_align_address((uintptr_t)(block + 1), alignment, &aligned)) {
        free(block);
        return NULL;
    }

    block->next = NULL;
    block->data = (unsigned char *)aligned;
    block->pos = block->data;
    block->end = block->data + size;
    block->size = size;
    return block;
}

static void *janus_pool_alloc_large(janus_pool_t *pool, size_t size, size_t alignment) {
    janus_pool_large_t *entry;
    void *raw;
    uintptr_t aligned = 0;
    size_t extra = 0;

    if (alignment > janus_pool_alignment()) {
        extra = alignment - 1u;
    }

    if (size > SIZE_MAX - extra) {
        return NULL;
    }

    raw = malloc(size + extra);
    if (raw == NULL) {
        return NULL;
    }

    if (!janus_pool_align_address((uintptr_t)raw, alignment, &aligned)) {
        free(raw);
        return NULL;
    }

    entry = (janus_pool_large_t *)malloc(sizeof(*entry));
    if (entry == NULL) {
        free(raw);
        return NULL;
    }

    entry->next = pool->large;
    entry->raw = raw;
    entry->data = (void *)aligned;
    entry->size = size;
    pool->large = entry;
    pool->bytes_allocated += size;
    return entry->data;
}

janus_pool_t *janus_pool_create(size_t block_size) {
    janus_pool_t *pool;
    janus_pool_block_t *block;

    if (block_size == 0) {
        block_size = JANUS_POOL_DEFAULT_BLOCK_SIZE;
    }
    if (block_size < JANUS_POOL_MIN_BLOCK_SIZE) {
        block_size = JANUS_POOL_MIN_BLOCK_SIZE;
    }

    pool = (janus_pool_t *)calloc(1, sizeof(*pool));
    if (pool == NULL) {
        return NULL;
    }

    block = janus_pool_block_create(block_size);
    if (block == NULL) {
        free(pool);
        return NULL;
    }

    pool->blocks = block;
    pool->current = block;
    pool->block_size = block_size;
    return pool;
}

void janus_pool_destroy(janus_pool_t *pool) {
    janus_pool_block_t *block;
    janus_pool_large_t *large;

    if (pool == NULL) {
        return;
    }

    block = pool->blocks;
    while (block != NULL) {
        janus_pool_block_t *next = block->next;
        free(block);
        block = next;
    }

    large = pool->large;
    while (large != NULL) {
        janus_pool_large_t *next = large->next;
        free(large->raw);
        free(large);
        large = next;
    }

    free(pool);
}

void janus_pool_reset(janus_pool_t *pool) {
    janus_pool_block_t *keep;
    janus_pool_block_t *block;
    janus_pool_large_t *large;

    if (pool == NULL) {
        return;
    }

    keep = pool->blocks;
    if (keep != NULL) {
        block = keep->next;
        keep->next = NULL;
        while (block != NULL) {
            janus_pool_block_t *next = block->next;
            free(block);
            block = next;
        }
        keep->pos = keep->data;
        pool->current = keep;
    } else {
        pool->current = NULL;
    }

    large = pool->large;
    while (large != NULL) {
        janus_pool_large_t *next = large->next;
        free(large->raw);
        free(large);
        large = next;
    }

    pool->large = NULL;
    pool->bytes_allocated = 0;
}

void *janus_pool_alloc(janus_pool_t *pool, size_t size) {
    janus_pool_block_t *block;
    uintptr_t aligned = 0;
    size_t alignment;

    if (pool == NULL || size == 0) {
        return NULL;
    }

    alignment = janus_pool_alignment();
    block = pool->current;

    if (block != NULL && janus_pool_align_address((uintptr_t)block->pos, alignment, &aligned)) {
        size_t used = (size_t)(aligned - (uintptr_t)block->data);

        if (used <= block->size && size <= block->size - used) {
            block->pos = (unsigned char *)(aligned + (uintptr_t)size);
            pool->bytes_allocated += size;
            return (void *)aligned;
        }
    }

    if (size > pool->block_size) {
        return janus_pool_alloc_large(pool, size, alignment);
    }

    block = janus_pool_block_create(pool->block_size);
    if (block == NULL) {
        return NULL;
    }

    block->next = pool->blocks;
    pool->blocks = block;
    pool->current = block;

    if (!janus_pool_align_address((uintptr_t)block->pos, alignment, &aligned)) {
        return NULL;
    }

    block->pos = (unsigned char *)(aligned + (uintptr_t)size);
    pool->bytes_allocated += size;
    return (void *)aligned;
}

void *janus_pool_calloc(janus_pool_t *pool, size_t count, size_t size) {
    size_t total;
    void *pointer;

    if (count != 0 && size > SIZE_MAX / count) {
        return NULL;
    }

    total = count * size;
    if (total == 0) {
        return NULL;
    }

    pointer = janus_pool_alloc(pool, total);
    if (pointer == NULL) {
        return NULL;
    }

    memset(pointer, 0, total);
    return pointer;
}

void *janus_pool_memalign(janus_pool_t *pool, size_t alignment, size_t size) {
    size_t default_alignment;

    if (pool == NULL || size == 0) {
        return NULL;
    }

    if (alignment == 0 || (alignment & (alignment - 1u)) != 0) {
        return NULL;
    }

    default_alignment = janus_pool_alignment();
    if (alignment <= default_alignment) {
        return janus_pool_alloc(pool, size);
    }

    return janus_pool_alloc_large(pool, size, alignment);
}

char *janus_pool_strdup(janus_pool_t *pool, const char *text) {
    size_t length;
    char *copy;

    if (pool == NULL || text == NULL) {
        return NULL;
    }

    length = strlen(text);
    if (length == SIZE_MAX) {
        return NULL;
    }

    copy = (char *)janus_pool_alloc(pool, length + 1u);
    if (copy == NULL) {
        return NULL;
    }

    memcpy(copy, text, length + 1u);
    return copy;
}

size_t janus_pool_bytes_allocated(const janus_pool_t *pool) {
    return pool != NULL ? pool->bytes_allocated : 0;
}

size_t janus_pool_block_size(const janus_pool_t *pool) {
    return pool != NULL ? pool->block_size : 0;
}
