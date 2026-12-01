/*
 * thread.h - Portable threads and mutexes.
 *
 * The concrete handles are stored in fixed, aligned opaque storage so this
 * header does not leak platform headers into the rest of the codebase.
 */
#ifndef JANUS_PLATFORM_THREAD_H
#define JANUS_PLATFORM_THREAD_H

#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>

typedef int (*janus_thread_fn_t)(void *argument);

typedef struct janus_thread {
    janus_thread_fn_t function;
    void *argument;
    _Alignas(16) unsigned char storage[64];
} janus_thread_t;

typedef struct janus_mutex {
    _Alignas(16) unsigned char storage[64];
} janus_mutex_t;

int janus_thread_create(janus_thread_t *thread, janus_thread_fn_t function, void *argument);
int janus_thread_join(janus_thread_t *thread);

/**
 * janus_thread_sleep_ms - Sleep for a bounded interval.
 * @milliseconds: duration in milliseconds; 0 yields the CPU.
 */
void janus_thread_sleep_ms(uint32_t milliseconds);

/**
 * janus_thread_hardware_concurrency - Best-effort CPU count.
 *
 * Return: number of logical CPUs, or 1 when it cannot be determined.
 */
unsigned int janus_thread_hardware_concurrency(void);

int janus_mutex_init(janus_mutex_t *mutex);
void janus_mutex_destroy(janus_mutex_t *mutex);
void janus_mutex_lock(janus_mutex_t *mutex);
void janus_mutex_unlock(janus_mutex_t *mutex);

#endif /* JANUS_PLATFORM_THREAD_H */
