#include "janus/http/request.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "janus/core/deadline.h"

static atomic_uint_fast64_t janus_http_request_id_counter;

void janus_http_request_init(janus_http_request_t *request, janus_pool_t *pool) {
    if (request == NULL) {
        return;
    }

    memset(request, 0, sizeof(*request));
    request->pool = pool;
    request->version = JANUS_HTTP_VERSION_11;
    request->body_mode = JANUS_HTTP_BODY_NONE;
    janus_http_headers_init(&request->headers, pool);
}

void janus_http_request_reset(janus_http_request_t *request) {
    janus_pool_t *pool;

    if (request == NULL) {
        return;
    }

    pool = request->pool;
    janus_http_request_init(request, pool);
}

void janus_http_request_assign_id(janus_http_request_t *request) {
    const janus_http_header_t *existing;
    char generated[40];
    char *copy;
    uint64_t sequence;
    int length;

    if (request == NULL || request->pool == NULL) {
        return;
    }
    existing = janus_http_headers_get_cstr(&request->headers, "x-request-id");
    if (existing != NULL && existing->value_len != 0 && existing->value_len <= 128u) {
        request->request_id = existing->value;
        request->request_id_len = existing->value_len;
        return;
    }
    sequence = atomic_fetch_add_explicit(&janus_http_request_id_counter, 1u, memory_order_relaxed);
    length = snprintf(generated, sizeof(generated), "%016llx%016llx",
                      (unsigned long long)janus_monotonic_ns(), (unsigned long long)sequence);
    if (length < 0 || (size_t)length >= sizeof(generated)) {
        return;
    }
    copy = (char *)janus_pool_alloc(request->pool, (size_t)length + 1u);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, generated, (size_t)length + 1u);
    request->request_id = copy;
    request->request_id_len = (size_t)length;
    (void)janus_http_headers_add(&request->headers, "X-Request-ID", 12, copy, (size_t)length);
}
