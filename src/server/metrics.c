#include "janus/server/metrics.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#define JANUS_METRICS_MAX_UPSTREAMS 64u
#define JANUS_METRICS_UPSTREAM_NAME 128u

typedef struct janus_metrics_upstream {
    char address[JANUS_METRICS_UPSTREAM_NAME];
    size_t address_len;
    atomic_uint_fast64_t attempts;
    atomic_uint_fast64_t failures;
    bool used;
} janus_metrics_upstream_t;

static janus_metrics_upstream_t janus_metrics_upstreams[JANUS_METRICS_MAX_UPSTREAMS];
static atomic_flag janus_metrics_upstream_lock = ATOMIC_FLAG_INIT;

static atomic_uint_fast64_t janus_metrics_requests_total;
static atomic_uint_fast64_t janus_metrics_requests_2xx;
static atomic_uint_fast64_t janus_metrics_requests_3xx;
static atomic_uint_fast64_t janus_metrics_requests_4xx;
static atomic_uint_fast64_t janus_metrics_requests_5xx;
static atomic_uint_fast64_t janus_metrics_connections_active;
static atomic_uint_fast64_t janus_metrics_connections_total;
static atomic_uint_fast64_t janus_metrics_bytes_read;
static atomic_uint_fast64_t janus_metrics_bytes_written;
static atomic_uint_fast64_t janus_metrics_upstream_errors;
static atomic_uint_fast64_t janus_metrics_upstream_protocol_errors;

void janus_metrics_record_request(int status) {
    atomic_fetch_add_explicit(&janus_metrics_requests_total, 1u, memory_order_relaxed);
    if (status >= 200 && status < 300) {
        atomic_fetch_add_explicit(&janus_metrics_requests_2xx, 1u, memory_order_relaxed);
    } else if (status >= 300 && status < 400) {
        atomic_fetch_add_explicit(&janus_metrics_requests_3xx, 1u, memory_order_relaxed);
    } else if (status >= 400 && status < 500) {
        atomic_fetch_add_explicit(&janus_metrics_requests_4xx, 1u, memory_order_relaxed);
    } else if (status >= 500 && status < 600) {
        atomic_fetch_add_explicit(&janus_metrics_requests_5xx, 1u, memory_order_relaxed);
    }
}

void janus_metrics_record_connection(bool open) {
    if (open) {
        atomic_fetch_add_explicit(&janus_metrics_connections_active, 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&janus_metrics_connections_total, 1u, memory_order_relaxed);
    } else {
        atomic_fetch_sub_explicit(&janus_metrics_connections_active, 1u, memory_order_relaxed);
    }
}

void janus_metrics_record_io(uint64_t bytes_read, uint64_t bytes_written) {
    atomic_fetch_add_explicit(&janus_metrics_bytes_read, bytes_read, memory_order_relaxed);
    atomic_fetch_add_explicit(&janus_metrics_bytes_written, bytes_written, memory_order_relaxed);
}

void janus_metrics_record_upstream_error(void) {
    atomic_fetch_add_explicit(&janus_metrics_upstream_errors, 1u, memory_order_relaxed);
}

void janus_metrics_record_upstream_protocol_error(void) {
    atomic_fetch_add_explicit(&janus_metrics_upstream_protocol_errors, 1u, memory_order_relaxed);
}

static void janus_metrics_upstream_acquire(void) {
    while (atomic_flag_test_and_set_explicit(&janus_metrics_upstream_lock, memory_order_acquire)) {
    }
}

static void janus_metrics_upstream_release(void) {
    atomic_flag_clear_explicit(&janus_metrics_upstream_lock, memory_order_release);
}

void janus_metrics_record_upstream(const char *address, size_t length, bool success) {
    size_t index;
    size_t slot = JANUS_METRICS_MAX_UPSTREAMS;

    if (address == NULL || length == 0 || length >= JANUS_METRICS_UPSTREAM_NAME) {
        return;
    }
    janus_metrics_upstream_acquire();
    for (index = 0; index < JANUS_METRICS_MAX_UPSTREAMS; index++) {
        janus_metrics_upstream_t *entry = &janus_metrics_upstreams[index];

        if (entry->used && entry->address_len == length &&
            memcmp(entry->address, address, length) == 0) {
            slot = index;
            break;
        }
    }
    if (slot == JANUS_METRICS_MAX_UPSTREAMS) {
        for (index = 0; index < JANUS_METRICS_MAX_UPSTREAMS; index++) {
            if (!janus_metrics_upstreams[index].used) {
                slot = index;
                memcpy(janus_metrics_upstreams[index].address, address, length);
                janus_metrics_upstreams[index].address[length] = '\0';
                janus_metrics_upstreams[index].address_len = length;
                janus_metrics_upstreams[index].used = true;
                break;
            }
        }
    }
    janus_metrics_upstream_release();
    if (slot == JANUS_METRICS_MAX_UPSTREAMS) {
        return;
    }
    atomic_fetch_add_explicit(&janus_metrics_upstreams[slot].attempts, 1u, memory_order_relaxed);
    if (!success) {
        atomic_fetch_add_explicit(&janus_metrics_upstreams[slot].failures, 1u,
                                  memory_order_relaxed);
    }
}

typedef struct janus_metrics_upstream_snapshot {
    char address[JANUS_METRICS_UPSTREAM_NAME];
    size_t address_len;
    uint64_t attempts;
    uint64_t failures;
} janus_metrics_upstream_snapshot_t;

static int janus_metrics_render_upstreams(janus_buffer_t *output) {
    janus_metrics_upstream_snapshot_t snapshots[JANUS_METRICS_MAX_UPSTREAMS];
    size_t count = 0;
    size_t index;

    janus_metrics_upstream_acquire();
    for (index = 0; index < JANUS_METRICS_MAX_UPSTREAMS; index++) {
        janus_metrics_upstream_t *entry = &janus_metrics_upstreams[index];

        if (!entry->used) {
            continue;
        }
        memcpy(snapshots[count].address, entry->address, sizeof(snapshots[count].address));
        snapshots[count].address_len = entry->address_len;
        snapshots[count].attempts = atomic_load_explicit(&entry->attempts, memory_order_relaxed);
        snapshots[count].failures = atomic_load_explicit(&entry->failures, memory_order_relaxed);
        count++;
    }
    janus_metrics_upstream_release();
    for (index = 0; index < count; index++) {
        char line[512];
        int written =
            snprintf(line, sizeof(line),
                     "janus_metrics_upstream_attempts_total{upstream=\"%s\"} %llu\n"
                     "janus_metrics_upstream_failures_total{upstream=\"%s\"} %llu\n",
                     snapshots[index].address, (unsigned long long)snapshots[index].attempts,
                     snapshots[index].address, (unsigned long long)snapshots[index].failures);

        if (written < 0 || (size_t)written >= sizeof(line)) {
            return -1;
        }
        if (janus_buffer_append(output, line, (size_t)written) != 0) {
            return -1;
        }
    }
    return 0;
}

static int janus_metrics_append_u64(janus_buffer_t *output, const char *name, uint64_t value) {
    char line[160];
    int written = snprintf(line, sizeof(line), "%s %llu\n", name, (unsigned long long)value);

    if (written < 0 || (size_t)written >= sizeof(line)) {
        return -1;
    }
    return janus_buffer_append(output, line, (size_t)written);
}

int janus_metrics_render(janus_buffer_t *output) {
    int result = 0;

    if (output == NULL) {
        return -1;
    }

#define JANUS_METRIC(metric)                                                                       \
    result = janus_metrics_append_u64(output, #metric,                                             \
                                      atomic_load_explicit(&metric, memory_order_relaxed));        \
    if (result != 0) {                                                                             \
        return result;                                                                             \
    }

    JANUS_METRIC(janus_metrics_requests_total);
    JANUS_METRIC(janus_metrics_requests_2xx);
    JANUS_METRIC(janus_metrics_requests_3xx);
    JANUS_METRIC(janus_metrics_requests_4xx);
    JANUS_METRIC(janus_metrics_requests_5xx);
    JANUS_METRIC(janus_metrics_connections_active);
    JANUS_METRIC(janus_metrics_connections_total);
    JANUS_METRIC(janus_metrics_bytes_read);
    JANUS_METRIC(janus_metrics_bytes_written);
    JANUS_METRIC(janus_metrics_upstream_errors);
    JANUS_METRIC(janus_metrics_upstream_protocol_errors);
#undef JANUS_METRIC
    return janus_metrics_render_upstreams(output);
}
