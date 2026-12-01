/*
 * deadline.h - Monotonic deadlines for timeouts.
 *
 * Deadlines are based on a monotonic clock so wall-clock changes cannot
 * extend a slowloris attack. Callers arm a deadline before an operation and
 * re-arm it after progress; the event loop and I/O wrappers check expiry.
 */
#ifndef JANUS_CORE_DEADLINE_H
#define JANUS_CORE_DEADLINE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct janus_deadline {
    uint64_t expires_ns;
    bool active;
} janus_deadline_t;

uint64_t janus_monotonic_ns(void);

void janus_deadline_clear(janus_deadline_t *deadline);

/**
 * janus_deadline_set_ms - Arm a deadline relative to now.
 * @deadline: deadline object.
 * @timeout_ms: timeout in milliseconds; 0 expires immediately.
 */
void janus_deadline_set_ms(janus_deadline_t *deadline, uint64_t timeout_ms);

bool janus_deadline_expired(const janus_deadline_t *deadline);

/**
 * janus_deadline_remaining_ms - Remaining time in milliseconds.
 *
 * Return: -1 when inactive, 0 when expired, otherwise rounded-up remaining ms.
 */
int64_t janus_deadline_remaining_ms(const janus_deadline_t *deadline);

#endif /* JANUS_CORE_DEADLINE_H */
