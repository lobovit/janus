#include "janus/core/deadline.h"

#include <limits.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

uint64_t janus_monotonic_ns(void) {
#if defined(_WIN32)
    static LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    uint64_t ticks;
    uint64_t per_second;
    uint64_t seconds;
    uint64_t remainder;

    if (frequency.QuadPart == 0) {
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
            return 0;
        }
    }
    if (!QueryPerformanceCounter(&counter)) {
        return 0;
    }

    ticks = (uint64_t)counter.QuadPart;
    per_second = (uint64_t)frequency.QuadPart;
    seconds = ticks / per_second;
    remainder = ticks % per_second;
    return (seconds * 1000000000ULL) + ((remainder * 1000000000ULL) / per_second);
#else
    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
        return 0;
    }
    return (uint64_t)now.tv_sec * 1000000000ULL + (uint64_t)now.tv_nsec;
#endif
}

void janus_deadline_clear(janus_deadline_t *deadline) {
    if (deadline == NULL) {
        return;
    }
    deadline->expires_ns = 0;
    deadline->active = false;
}

void janus_deadline_set_ms(janus_deadline_t *deadline, uint64_t timeout_ms) {
    uint64_t now;

    if (deadline == NULL) {
        return;
    }

    now = janus_monotonic_ns();
    if (timeout_ms == 0) {
        deadline->expires_ns = now;
        deadline->active = true;
        return;
    }

    if (timeout_ms > (UINT64_MAX - now) / 1000000ULL) {
        deadline->expires_ns = UINT64_MAX;
    } else {
        deadline->expires_ns = now + (timeout_ms * 1000000ULL);
    }
    deadline->active = true;
}

bool janus_deadline_expired(const janus_deadline_t *deadline) {
    if (deadline == NULL || !deadline->active) {
        return false;
    }
    return janus_monotonic_ns() >= deadline->expires_ns;
}

int64_t janus_deadline_remaining_ms(const janus_deadline_t *deadline) {
    uint64_t now;
    uint64_t remaining;

    if (deadline == NULL || !deadline->active) {
        return -1;
    }

    now = janus_monotonic_ns();
    if (now >= deadline->expires_ns) {
        return 0;
    }

    remaining = (deadline->expires_ns - now + 999999ULL) / 1000000ULL;
    if (remaining > (uint64_t)INT64_MAX) {
        return INT64_MAX;
    }
    return (int64_t)remaining;
}
