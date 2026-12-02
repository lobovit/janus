#include "janus/server/metrics.h"

#include <stdatomic.h>
#include <stdio.h>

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
#undef JANUS_METRIC
    return 0;
}
