/*
 * io.h - Mandatory I/O wrappers.
 *
 * All network reads and writes must go through these functions. This is the
 * single choke point where byte accounting, cancellation, and (in a later
 * phase) deadlines and TLS are enforced, so callers cannot accidentally
 * bypass slowloris protection or rate accounting.
 */
#ifndef JANUS_PLATFORM_IO_H
#define JANUS_PLATFORM_IO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/platform/net.h"

typedef struct janus_io {
    janus_socket_t fd;
    uint64_t bytes_read;
    uint64_t bytes_written;
    bool closed;
    void *tls;
} janus_io_t;

void janus_io_init(janus_io_t *io, janus_socket_t fd);
void janus_io_set_tls(janus_io_t *io, void *tls);
void janus_io_tls_destroy(janus_io_t *io);

/**
 * janus_io_read - Read from the socket.
 * @io: I/O object.
 * @buffer: destination buffer.
 * @length: maximum bytes to read.
 * @bytes_read: receives the byte count; 0 means orderly EOF.
 *
 * Return: 0 on success (including EOF), -EAGAIN when no data is available,
 * or another negative errno on failure.
 */
int janus_io_read(janus_io_t *io, void *buffer, size_t length, size_t *bytes_read);
int janus_io_peek(janus_io_t *io, void *buffer, size_t length, size_t *bytes_read);

/**
 * janus_io_write - Write to the socket.
 * @io: I/O object.
 * @buffer: source bytes.
 * @length: maximum bytes to write.
 * @bytes_written: receives the byte count.
 *
 * Return: 0 on success, -EAGAIN when the socket would block, or another
 * negative errno on failure.
 */
int janus_io_write(janus_io_t *io, const void *buffer, size_t length, size_t *bytes_written);

/**
 * janus_io_shutdown_write - Half-close the write side.
 */
int janus_io_shutdown_write(janus_io_t *io);

#endif /* JANUS_PLATFORM_IO_H */
