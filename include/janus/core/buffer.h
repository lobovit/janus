/*
 * buffer.h - Growable contiguous byte buffer.
 *
 * Buffers track an unread window [start, end). Consuming data advances
 * start; reserve compacts before growing so long-lived connections do not
 * leak capacity. All length arithmetic is overflow-checked.
 */
#ifndef JANUS_CORE_BUFFER_H
#define JANUS_CORE_BUFFER_H

#include <stdbool.h>
#include <stddef.h>

enum {
    JANUS_BUFFER_DEFAULT_CAPACITY = 4 * 1024,
};

typedef struct janus_buffer {
    unsigned char *data;
    size_t capacity;
    size_t start;
    size_t end;
    bool owns_data;
} janus_buffer_t;

/**
 * janus_buffer_init - Initialize an empty buffer.
 * @buf: buffer object (must not be NULL).
 * @initial_capacity: initial capacity; 0 selects the default.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_buffer_init(janus_buffer_t *buf, size_t initial_capacity);

/**
 * janus_buffer_free - Release the backing storage.
 * @buf: buffer (may be NULL).
 */
void janus_buffer_free(janus_buffer_t *buf);

void janus_buffer_clear(janus_buffer_t *buf);

/**
 * janus_buffer_reserve - Ensure room for @additional bytes after the end.
 * @buf: buffer (must not be NULL).
 * @additional: bytes to reserve.
 *
 * Return: 0 on success, -EOVERFLOW or -ENOMEM on failure.
 */
int janus_buffer_reserve(janus_buffer_t *buf, size_t additional);

/**
 * janus_buffer_append - Append bytes, handling self-overlapping sources.
 * @buf: buffer (must not be NULL).
 * @data: source bytes; may alias the buffer.
 * @length: number of bytes.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_buffer_append(janus_buffer_t *buf, const void *data, size_t length);
int janus_buffer_append_str(janus_buffer_t *buf, const char *text);
int janus_buffer_append_byte(janus_buffer_t *buf, unsigned char byte);

size_t janus_buffer_length(const janus_buffer_t *buf);
size_t janus_buffer_capacity(const janus_buffer_t *buf);
unsigned char *janus_buffer_data(const janus_buffer_t *buf);
const unsigned char *janus_buffer_const_data(const janus_buffer_t *buf);

/**
 * janus_buffer_consume - Drop up to @length bytes from the front.
 * @buf: buffer (may be NULL).
 * @length: number of bytes to consume.
 */
void janus_buffer_consume(janus_buffer_t *buf, size_t length);

/**
 * janus_buffer_compact - Move the unread window to offset zero.
 * @buf: buffer (may be NULL).
 */
void janus_buffer_compact(janus_buffer_t *buf);

#endif /* JANUS_CORE_BUFFER_H */
