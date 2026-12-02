/*
 * poll.h - Cross-platform readiness polling for the event loop.
 *
 * Callers set want_read/want_write before each wait. The wait fills readable,
 * writable and error for the descriptors that are ready. Error readiness is
 * reported alongside the requested direction so callers can drain or close.
 */
#ifndef JANUS_PLATFORM_POLL_H
#define JANUS_PLATFORM_POLL_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/core/error.h"
#include "janus/platform/net.h"

typedef struct janus_poll_entry {
    janus_socket_t fd;
    bool want_read;
    bool want_write;
    bool readable;
    bool writable;
    bool error;
} janus_poll_entry_t;

int janus_poll_wait(janus_poll_entry_t *entries, size_t count, int timeout_ms,
                    janus_error_t *error);

#endif /* JANUS_PLATFORM_POLL_H */
