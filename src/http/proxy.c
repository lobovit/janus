#include "janus/http/proxy.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/body.h"
#include "janus/http/h2_client.h"
#include "janus/http/h2_client_async.h"
#include "janus/http/h2_response.h"
#include "janus/http/headers.h"
#include "janus/http/limits.h"
#include "janus/http/method.h"
#include "janus/http/response.h"
#include "janus/http/status.h"
#include "janus/platform/net.h"
#include "janus/platform/thread.h"
#include "janus/server/metrics.h"
#if defined(JANUS_TLS)
#include "janus/platform/tls.h"
#endif

enum {
    JANUS_PROXY_READ_CHUNK = 8192,
};

typedef struct janus_proxy_runtime {
    uint32_t connect_timeout_ms;
    uint32_t io_timeout_ms;
    uint32_t pool_idle_ms;
    uint32_t max_idle_per_upstream;
    uint32_t max_idle_total;
    uint32_t max_upstream_header_bytes;
    uint32_t max_upstream_header_count;
} janus_proxy_runtime_t;

static janus_proxy_runtime_t janus_proxy_runtime = {
    JANUS_DEFAULT_UPSTREAM_CONNECT_MS,
    JANUS_DEFAULT_UPSTREAM_IO_MS,
    JANUS_DEFAULT_POOL_IDLE_MS,
    JANUS_DEFAULT_MAX_IDLE_PER_UPSTREAM,
    JANUS_DEFAULT_MAX_IDLE_TOTAL,
    JANUS_DEFAULT_MAX_UPSTREAM_HEADER_BYTES,
    JANUS_DEFAULT_MAX_UPSTREAM_HEADER_COUNT,
};

static uint32_t janus_proxy_retry_delay_ms(const janus_reverse_proxy_config_t *config,
                                           size_t retry_index);

static atomic_uint janus_proxy_round_robin;
static atomic_flag janus_proxy_lock = ATOMIC_FLAG_INIT;

typedef struct janus_proxy_response_meta {
    int status;
    enum janus_http_version upstream_version;
    janus_http_headers_t headers;
    bool has_content_length;
    uint64_t content_length;
    bool chunked;
    bool keep_alive;
} janus_proxy_response_meta_t;

typedef struct janus_proxy_pool_entry {
    janus_socket_t fd;
    void *tls;
    const janus_upstream_config_t *upstream;
    uint64_t last_used_ns;
    struct janus_proxy_pool_entry *next;
} janus_proxy_pool_entry_t;

typedef struct janus_proxy_health_entry {
    const janus_upstream_config_t *upstream;
    uint32_t failures;
    uint64_t down_until_ns;
    struct janus_proxy_health_entry *next;
} janus_proxy_health_entry_t;

typedef struct janus_proxy_health_target {
    const janus_upstream_config_t *upstream;
    const char *uri;
    size_t uri_len;
    uint32_t interval_ms;
    uint32_t timeout_ms;
    uint64_t next_probe_ns;
    int last_state;
    struct janus_proxy_health_target *next;
} janus_proxy_health_target_t;

static janus_proxy_pool_entry_t *janus_proxy_pool;
static size_t janus_proxy_pool_count;
static janus_proxy_health_entry_t *janus_proxy_health;
static janus_proxy_health_target_t *janus_proxy_health_targets;
#if defined(JANUS_TLS)
static janus_tls_client_context_t *janus_proxy_tls_verify;
static janus_tls_client_context_t *janus_proxy_tls_insecure;
#endif
static janus_thread_t janus_proxy_health_thread;
static janus_logger_t *janus_proxy_health_logger;
static atomic_bool janus_proxy_health_stop;
static bool janus_proxy_health_running;
static _Thread_local bool janus_proxy_health_probe_active;

void janus_http_proxy_stop_health(void);

static void janus_proxy_lock_acquire(void) {
    while (atomic_flag_test_and_set_explicit(&janus_proxy_lock, memory_order_acquire)) {
    }
}

static void janus_proxy_lock_release(void) {
    atomic_flag_clear_explicit(&janus_proxy_lock, memory_order_release);
}

#if defined(JANUS_TLS)
static janus_tls_client_context_t *janus_proxy_tls_context_get(bool verify) {
    janus_tls_client_context_t **slot =
        verify ? &janus_proxy_tls_verify : &janus_proxy_tls_insecure;
    janus_tls_client_context_t *context;
    janus_tls_client_context_t *created = NULL;
    janus_error_t error;

    janus_proxy_lock_acquire();
    context = *slot;
    janus_proxy_lock_release();
    if (context != NULL) {
        return context;
    }

    janus_error_clear(&error);
    if (janus_tls_client_context_create(verify, &created, &error) != 0) {
        return NULL;
    }
    {
        static const char *const alpn[] = {"h2", "http/1.1"};

        if (janus_tls_client_context_set_alpn(created, alpn, 2, &error) != 0) {
            janus_tls_client_context_destroy(created);
            return NULL;
        }
    }

    janus_proxy_lock_acquire();
    if (*slot == NULL) {
        *slot = created;
        created = NULL;
    }
    context = *slot;
    janus_proxy_lock_release();
    janus_tls_client_context_destroy(created);
    return context;
}
#endif

static void janus_proxy_pool_entry_discard(janus_proxy_pool_entry_t *entry) {
#if defined(JANUS_TLS)
    if (entry->tls != NULL) {
        janus_tls_connection_destroy((janus_tls_connection_t *)entry->tls);
    }
#endif
    janus_net_close(entry->fd);
    free(entry);
}

void janus_http_proxy_set_runtime(const janus_config_t *config) {
    uint32_t upstream_header_count = JANUS_DEFAULT_MAX_UPSTREAM_HEADER_COUNT;

    if (config == NULL) {
        janus_proxy_runtime.connect_timeout_ms = JANUS_DEFAULT_UPSTREAM_CONNECT_MS;
        janus_proxy_runtime.io_timeout_ms = JANUS_DEFAULT_UPSTREAM_IO_MS;
        janus_proxy_runtime.pool_idle_ms = JANUS_DEFAULT_POOL_IDLE_MS;
        janus_proxy_runtime.max_idle_per_upstream = JANUS_DEFAULT_MAX_IDLE_PER_UPSTREAM;
        janus_proxy_runtime.max_idle_total = JANUS_DEFAULT_MAX_IDLE_TOTAL;
        janus_proxy_runtime.max_upstream_header_bytes = JANUS_DEFAULT_MAX_UPSTREAM_HEADER_BYTES;
        janus_proxy_runtime.max_upstream_header_count = JANUS_DEFAULT_MAX_UPSTREAM_HEADER_COUNT;
        return;
    }

    janus_proxy_runtime.connect_timeout_ms = config->timeouts.upstream_connect_ms;
    janus_proxy_runtime.io_timeout_ms = config->timeouts.upstream_io_ms;
    janus_proxy_runtime.pool_idle_ms = config->timeouts.pool_idle_ms;
    janus_proxy_runtime.max_idle_per_upstream = config->proxy.max_idle_per_upstream;
    janus_proxy_runtime.max_idle_total = config->proxy.max_idle_total;
    janus_proxy_runtime.max_upstream_header_bytes = config->proxy.max_upstream_header_bytes;
    if (config->limits.max_header_count != 0) {
        upstream_header_count = config->limits.max_header_count > UINT32_MAX
                                    ? UINT32_MAX
                                    : (uint32_t)config->limits.max_header_count;
    }
    janus_proxy_runtime.max_upstream_header_count = upstream_header_count;
}

static janus_proxy_health_entry_t *
janus_proxy_health_find(const janus_upstream_config_t *upstream) {
    janus_proxy_health_entry_t *entry;

    for (entry = janus_proxy_health; entry != NULL; entry = entry->next) {
        if (entry->upstream == upstream) {
            return entry;
        }
    }
    return NULL;
}

static bool janus_proxy_health_available(const janus_upstream_config_t *upstream) {
    janus_proxy_health_entry_t *entry;
    uint64_t now;
    bool available = true;

    if (upstream->max_fails == 0) {
        return true;
    }

    now = janus_monotonic_ns();
    janus_proxy_lock_acquire();
    entry = janus_proxy_health_find(upstream);
    if (entry != NULL && entry->down_until_ns != 0) {
        if (now < entry->down_until_ns) {
            available = false;
        } else {
            entry->failures = 0;
            entry->down_until_ns = 0;
        }
    }
    janus_proxy_lock_release();
    return available;
}

static void janus_proxy_health_record(const janus_upstream_config_t *upstream, bool success) {
    janus_proxy_health_entry_t *entry;
    janus_proxy_health_entry_t *new_entry = NULL;
    uint64_t now;

    if (!janus_proxy_health_probe_active) {
        janus_metrics_record_upstream(upstream->address, upstream->address_len, success);
    }
    if (upstream->max_fails == 0) {
        return;
    }

    now = janus_monotonic_ns();
    janus_proxy_lock_acquire();
    entry = janus_proxy_health_find(upstream);
    if (entry == NULL) {
        janus_proxy_lock_release();
        new_entry = (janus_proxy_health_entry_t *)calloc(1, sizeof(*new_entry));
        if (new_entry == NULL) {
            return;
        }
        new_entry->upstream = upstream;
        janus_proxy_lock_acquire();
        entry = janus_proxy_health_find(upstream);
        if (entry == NULL) {
            new_entry->next = janus_proxy_health;
            janus_proxy_health = new_entry;
            entry = new_entry;
            new_entry = NULL;
        }
    }

    if (success) {
        entry->failures = 0;
        entry->down_until_ns = 0;
    } else {
        entry->failures++;
        if (entry->failures >= upstream->max_fails) {
            entry->failures = 0;
            entry->down_until_ns = now + ((uint64_t)upstream->fail_timeout_ms * 1000000ULL);
        }
    }
    janus_proxy_lock_release();
    free(new_entry);
}

static bool janus_proxy_pool_acquire(const janus_upstream_config_t *upstream,
                                     janus_socket_t *fd_out, void **tls_out) {
    janus_proxy_pool_entry_t **link;
    janus_proxy_pool_entry_t *expired = NULL;
    janus_proxy_pool_entry_t *found = NULL;
    uint64_t now = janus_monotonic_ns();
    uint64_t timeout_ns = (uint64_t)janus_proxy_runtime.pool_idle_ms * 1000000ULL;

    janus_proxy_lock_acquire();
    link = &janus_proxy_pool;
    while (*link != NULL) {
        janus_proxy_pool_entry_t *entry = *link;

        if (entry->upstream == upstream) {
            *link = entry->next;
            janus_proxy_pool_count--;
            if (now - entry->last_used_ns > timeout_ns) {
                entry->next = expired;
                expired = entry;
                continue;
            }
            found = entry;
            break;
        }
        link = &entry->next;
    }
    janus_proxy_lock_release();

    while (expired != NULL) {
        janus_proxy_pool_entry_t *next = expired->next;

        janus_proxy_pool_entry_discard(expired);
        expired = next;
    }
    if (found != NULL) {
        *fd_out = found->fd;
        *tls_out = found->tls;
        free(found);
        return true;
    }
    return false;
}

static bool janus_proxy_pool_acquire_usable(const janus_upstream_config_t *upstream,
                                            janus_socket_t *fd_out, void **tls_out) {
    while (janus_proxy_pool_acquire(upstream, fd_out, tls_out)) {
        if (janus_net_idle_connection_usable(*fd_out)) {
            return true;
        }
#if defined(JANUS_TLS)
        if (*tls_out != NULL) {
            janus_tls_connection_destroy((janus_tls_connection_t *)*tls_out);
            *tls_out = NULL;
        }
#endif
        janus_net_close(*fd_out);
    }
    return false;
}

static void janus_proxy_pool_release(const janus_upstream_config_t *upstream, janus_socket_t fd,
                                     void *tls) {
    janus_proxy_pool_entry_t *entry;
    size_t per_upstream = 0;

    if (!janus_net_is_valid(fd)) {
        return;
    }

    entry = (janus_proxy_pool_entry_t *)malloc(sizeof(*entry));
    if (entry == NULL) {
#if defined(JANUS_TLS)
        if (tls != NULL) {
            janus_tls_connection_destroy((janus_tls_connection_t *)tls);
        }
#endif
        janus_net_close(fd);
        return;
    }

    janus_proxy_lock_acquire();
    if (janus_proxy_pool_count >= janus_proxy_runtime.max_idle_total) {
        janus_proxy_lock_release();
        free(entry);
#if defined(JANUS_TLS)
        if (tls != NULL) {
            janus_tls_connection_destroy((janus_tls_connection_t *)tls);
        }
#endif
        janus_net_close(fd);
        return;
    }

    {
        janus_proxy_pool_entry_t *current;

        for (current = janus_proxy_pool; current != NULL; current = current->next) {
            if (current->upstream == upstream) {
                per_upstream++;
            }
        }
    }
    if (per_upstream >= janus_proxy_runtime.max_idle_per_upstream) {
        janus_proxy_lock_release();
        free(entry);
#if defined(JANUS_TLS)
        if (tls != NULL) {
            janus_tls_connection_destroy((janus_tls_connection_t *)tls);
        }
#endif
        janus_net_close(fd);
        return;
    }

    entry->fd = fd;
    entry->tls = tls;
    entry->upstream = upstream;
    entry->last_used_ns = janus_monotonic_ns();
    entry->next = janus_proxy_pool;
    janus_proxy_pool = entry;
    janus_proxy_pool_count++;
    janus_proxy_lock_release();
}
void janus_http_proxy_shutdown(void) {
    janus_proxy_pool_entry_t *pool_entry;
    janus_proxy_health_entry_t *health_entry;

    janus_http_proxy_stop_health();

    janus_proxy_lock_acquire();
    pool_entry = janus_proxy_pool;
    janus_proxy_pool = NULL;
    janus_proxy_pool_count = 0;
    health_entry = janus_proxy_health;
    janus_proxy_health = NULL;
    janus_proxy_lock_release();

    while (pool_entry != NULL) {
        janus_proxy_pool_entry_t *next = pool_entry->next;

        janus_proxy_pool_entry_discard(pool_entry);
        pool_entry = next;
    }
    while (health_entry != NULL) {
        janus_proxy_health_entry_t *next = health_entry->next;

        free(health_entry);
        health_entry = next;
    }
    janus_h2_async_shutdown();
#if defined(JANUS_TLS)
    janus_tls_client_context_destroy(janus_proxy_tls_verify);
    janus_tls_client_context_destroy(janus_proxy_tls_insecure);
    janus_proxy_tls_verify = NULL;
    janus_proxy_tls_insecure = NULL;
#endif
}

typedef struct janus_proxy_client {
    janus_http_response_t *http1;
    janus_h2_response_t *h2;
    janus_io_t *io;
    janus_buffer_t *output;
    janus_pool_t *pool;
    bool client_tls;
    bool head_only;
    bool no_body;
    janus_http_headers_t trailers;
    bool trailers_initialized;
} janus_proxy_client_t;

typedef struct janus_proxy_sink {
    janus_proxy_client_t *client;
    janus_error_t *error;
} janus_proxy_sink_t;

static bool janus_proxy_header_skip(const char *name, size_t name_len) {
    static const char *const skipped[] = {
        "connection",
        "keep-alive",
        "proxy-connection",
        "proxy-authenticate",
        "proxy-authorization",
        "te",
        "trailer",
        "transfer-encoding",
        "upgrade",
        "alt-svc",
        "content-length",
        "host",
        "expect",
        "x-forwarded-for",
        "x-forwarded-proto",
        "x-forwarded-host",
        "forwarded",
    };
    size_t index;

    for (index = 0; index < sizeof(skipped) / sizeof(skipped[0]); index++) {
        if (janus_http_header_name_equals(name, name_len, skipped[index])) {
            return true;
        }
    }
    return false;
}
static bool janus_proxy_nominated(const janus_http_headers_t *headers, const char *name,
                                  size_t name_len) {
    const janus_http_header_t *header;

    (void)name_len;

    for (header = headers->head; header != NULL; header = header->next) {
        if (janus_http_header_name_equals(header->name, header->name_len, "connection") &&
            janus_http_token_list_contains(header->value, header->value_len, name)) {
            return true;
        }
    }
    return false;
}

static bool janus_proxy_parse_u64(const char *text, size_t length, uint64_t *out) {
    uint64_t value = 0;
    size_t index;

    if (length == 0) {
        return false;
    }
    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        uint64_t digit;

        if (byte < '0' || byte > '9') {
            return false;
        }
        digit = (uint64_t)(byte - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = (value * 10u) + digit;
    }
    *out = value;
    return true;
}

static bool janus_proxy_ascii_equal_ci(const char *left, size_t left_len, const char *right,
                                       size_t right_len) {
    size_t index;

    if (left_len != right_len) {
        return false;
    }
    for (index = 0; index < left_len; index++) {
        unsigned char a = (unsigned char)left[index];
        unsigned char b = (unsigned char)right[index];

        if (a >= 'A' && a <= 'Z') {
            a = (unsigned char)(a + ('a' - 'A'));
        }
        if (b >= 'A' && b <= 'Z') {
            b = (unsigned char)(b + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static int janus_proxy_read_more(janus_io_t *io, janus_buffer_t *input, bool *eof,
                                 janus_error_t *error) {
    unsigned char scratch[JANUS_PROXY_READ_CHUNK];
    size_t bytes_read = 0;
    int result;

    *eof = false;
    result = janus_io_read(io, scratch, sizeof(scratch), &bytes_read);
    if (result == 0) {
        if (bytes_read == 0) {
            *eof = true;
            return 0;
        }
        if (janus_buffer_append(input, scratch, bytes_read) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering upstream response");
            return -ENOMEM;
        }
        return 0;
    }
    if (result == -EAGAIN || result == -ETIMEDOUT) {
        JANUS_ERROR_SET(error, -ETIMEDOUT, "upstream read timed out");
        return -ETIMEDOUT;
    }
    JANUS_ERROR_SET(error, result, "upstream read failed");
    return result;
}

static size_t janus_proxy_find_header_end(const unsigned char *data, size_t length) {
    size_t index;

    if (data == NULL || length < 4u) {
        return SIZE_MAX;
    }
    for (index = 0; index + 3u < length; index++) {
        if (data[index] == '\r' && data[index + 1u] == '\n' && data[index + 2u] == '\r' &&
            data[index + 3u] == '\n') {
            return index;
        }
    }
    return SIZE_MAX;
}

static int janus_proxy_parse_status_line(const char *line, size_t line_len,
                                         janus_proxy_response_meta_t *meta) {
    size_t index = 9;
    int status;

    if (line_len < 12u) {
        return -EINVAL;
    }
    if (memcmp(line, "HTTP/1.1", 8) == 0) {
        meta->upstream_version = JANUS_HTTP_VERSION_11;
    } else if (memcmp(line, "HTTP/1.0", 8) == 0) {
        meta->upstream_version = JANUS_HTTP_VERSION_10;
    } else {
        return -EINVAL;
    }
    if (line[8] != ' ') {
        return -EINVAL;
    }
    if (line[index] < '0' || line[index] > '9' || line[index + 1u] < '0' ||
        line[index + 1u] > '9' || line[index + 2u] < '0' || line[index + 2u] > '9') {
        return -EINVAL;
    }
    status = (int)(line[index] - '0') * 100 + (int)(line[index + 1u] - '0') * 10 +
             (int)(line[index + 2u] - '0');
    if (status < 100 || status > 599) {
        return -EINVAL;
    }
    if (status < 200 && status != 103) {
        return -EINVAL;
    }
    if (line_len > 12u && line[12] != ' ') {
        return -EINVAL;
    }
    for (index = 13u; index < line_len; index++) {
        unsigned char byte = (unsigned char)line[index];

        if ((byte < 0x20u && byte != '\t') || byte == 0x7fu) {
            return -EINVAL;
        }
    }
    meta->status = status;
    return 0;
}

static int janus_proxy_parse_headers(janus_pool_t *pool, const unsigned char *data,
                                     size_t header_end, janus_proxy_response_meta_t *meta,
                                     janus_error_t *error) {
    size_t position = 0;
    size_t header_count = 0;
    bool has_transfer_encoding = false;
    bool have_status = false;

    memset(meta, 0, sizeof(*meta));
    janus_http_headers_init(&meta->headers, pool);

    while (position < header_end) {
        const unsigned char *cr =
            (const unsigned char *)memchr(data + position, '\r', header_end - position);
        size_t line_len;
        const char *line = (const char *)data + position;

        if (cr == NULL) {
            line_len = header_end - position;
            position = header_end;
        } else {
            size_t cr_index = (size_t)(cr - data);

            if (cr_index + 1u >= header_end || data[cr_index + 1u] != '\n') {
                JANUS_ERROR_SET(error, -EIO, "malformed upstream line ending");
                return -EIO;
            }
            line_len = cr_index - position;
            position = cr_index + 2u;
        }

        if (!have_status) {
            if (janus_proxy_parse_status_line(line, line_len, meta) != 0) {
                JANUS_ERROR_SET(error, -EIO, "invalid upstream status line");
                return -EIO;
            }
            have_status = true;
            continue;
        }

        if (line_len == 0) {
            continue;
        }
        if (line[0] == ' ' || line[0] == '\t') {
            JANUS_ERROR_SET(error, -EIO, "obsolete upstream line folding");
            return -EIO;
        }
        if (header_count >= janus_proxy_runtime.max_upstream_header_count) {
            JANUS_ERROR_SET(error, -EIO, "too many upstream response headers");
            return -EIO;
        }
        header_count++;

        {
            const char *colon = (const char *)memchr(line, ':', line_len);
            size_t name_len;
            const char *value;
            size_t value_len;

            if (colon == NULL) {
                JANUS_ERROR_SET(error, -EIO, "upstream header without colon");
                return -EIO;
            }
            name_len = (size_t)(colon - line);
            if (name_len == 0) {
                JANUS_ERROR_SET(error, -EIO, "empty upstream header name");
                return -EIO;
            }
            if (colon > line && (colon[-1] == ' ' || colon[-1] == '\t')) {
                JANUS_ERROR_SET(error, -EIO, "whitespace before upstream colon");
                return -EIO;
            }
            if (!janus_http_header_name_valid(line, name_len, false)) {
                JANUS_ERROR_SET(error, -EIO, "invalid upstream header name");
                return -EIO;
            }

            value = colon + 1;
            value_len = line_len - name_len - 1u;
            while (value_len > 0 && (*value == ' ' || *value == '\t')) {
                value++;
                value_len--;
            }
            while (value_len > 0 &&
                   (value[value_len - 1u] == ' ' || value[value_len - 1u] == '\t')) {
                value_len--;
            }
            if (!janus_http_header_value_valid(value, value_len)) {
                JANUS_ERROR_SET(error, -EIO, "invalid upstream header value");
                return -EIO;
            }

            if (janus_http_header_name_equals(line, name_len, "content-length")) {
                uint64_t content_length;

                if (meta->has_content_length) {
                    JANUS_ERROR_SET(error, -EIO, "duplicate upstream Content-Length");
                    return -EIO;
                }
                if (!janus_proxy_parse_u64(value, value_len, &content_length)) {
                    JANUS_ERROR_SET(error, -EIO, "invalid upstream Content-Length");
                    return -EIO;
                }
                meta->has_content_length = true;
                meta->content_length = content_length;
            } else if (janus_http_header_name_equals(line, name_len, "transfer-encoding")) {
                if (has_transfer_encoding) {
                    JANUS_ERROR_SET(error, -EIO, "duplicate upstream Transfer-Encoding");
                    return -EIO;
                }
                if (!janus_proxy_ascii_equal_ci(value, value_len, "chunked", 7)) {
                    JANUS_ERROR_SET(error, -EIO, "unsupported upstream Transfer-Encoding");
                    return -EIO;
                }
                has_transfer_encoding = true;
                meta->chunked = true;
            }

            if (janus_http_headers_add(&meta->headers, line, name_len, value, value_len) != 0) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory storing upstream header");
                return -ENOMEM;
            }
        }
    }

    if (!have_status) {
        JANUS_ERROR_SET(error, -EIO, "missing upstream status line");
        return -EIO;
    }
    if (meta->has_content_length && meta->chunked) {
        JANUS_ERROR_SET(error, -EIO,
                        "upstream Content-Length and Transfer-Encoding are mutually exclusive");
        return -EIO;
    }

    meta->keep_alive = !janus_proxy_nominated(&meta->headers, "close", 5);
    if (meta->upstream_version == JANUS_HTTP_VERSION_10) {
        meta->keep_alive =
            meta->keep_alive && janus_proxy_nominated(&meta->headers, "keep-alive", 10);
    }
    if (!meta->has_content_length && !meta->chunked) {
        meta->keep_alive = false;
    }
    return 0;
}

static int janus_proxy_read_headers(janus_io_t *io, janus_buffer_t *input, janus_pool_t *pool,
                                    janus_proxy_response_meta_t *meta, janus_error_t *error) {
    unsigned int interim_responses = 0;

    for (;;) {
        const unsigned char *data = janus_buffer_const_data(input);
        size_t length = janus_buffer_length(input);
        size_t header_end = janus_proxy_find_header_end(data, length);

        if (header_end != SIZE_MAX) {
            int result = janus_proxy_parse_headers(pool, data, header_end, meta, error);
            if (result != 0) {
                if (result == -EIO) {
                    janus_metrics_record_upstream_protocol_error();
                }
                return result;
            }
            janus_buffer_consume(input, header_end + 4u);
            if (meta->status == 103) {
                if (interim_responses >= 8u) {
                    JANUS_ERROR_SET(error, -E2BIG, "too many upstream interim responses");
                    return -E2BIG;
                }
                interim_responses++;
                continue;
            }
            return 0;
        }

        if (length > janus_proxy_runtime.max_upstream_header_bytes) {
            JANUS_ERROR_SET(error, -E2BIG, "upstream response header block too large");
            return -E2BIG;
        }

        {
            bool eof = false;
            int result = janus_proxy_read_more(io, input, &eof, error);

            if (result != 0) {
                return result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream closed before response headers");
                return -EIO;
            }
        }
    }
}

static int janus_proxy_flush_client(janus_io_t *client_io, janus_buffer_t *output,
                                    janus_error_t *error) {
    const unsigned char *data = janus_buffer_const_data(output);
    size_t length = janus_buffer_length(output);
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(client_io, data + offset, length - offset, &written);

        if (result == 0 && written > 0) {
            offset += written;
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            JANUS_ERROR_SET(error, -ETIMEDOUT, "client write timed out");
            return -ETIMEDOUT;
        }
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "client write failed");
            return result;
        }
        JANUS_ERROR_SET(error, -EIO, "client write made no progress");
        return -EIO;
    }

    janus_buffer_clear(output);
    return 0;
}

static int janus_proxy_client_write(janus_proxy_client_t *client, const unsigned char *data,
                                    size_t length, janus_error_t *error) {
    if (client->h2 != NULL) {
        if (client->head_only || client->no_body || client->h2->ended || length == 0) {
            return 0;
        }
        return janus_h2_response_write_data(client->h2, data, length, false, error);
    }
    if (janus_http_response_write(client->http1, data, length) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to write client response body");
        return -EIO;
    }
    return janus_proxy_flush_client(client->io, client->output, error);
}

static int janus_proxy_client_add_trailers(janus_proxy_client_t *client,
                                           const janus_http_headers_t *source,
                                           janus_error_t *error) {
    const janus_http_header_t *header;

    if (source == NULL || source->count == 0) {
        return 0;
    }
    if (!client->trailers_initialized) {
        janus_http_headers_init(&client->trailers, client->pool);
        client->trailers_initialized = true;
    }
    for (header = source->head; header != NULL; header = header->next) {
        if (janus_http_headers_add(&client->trailers, header->name, header->name_len, header->value,
                                   header->value_len) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying response trailers");
            return -ENOMEM;
        }
    }
    return 0;
}

static int janus_proxy_client_end(janus_proxy_client_t *client, janus_error_t *error) {
    if (client->h2 != NULL) {
        janus_h2_header_field_t *fields = NULL;
        size_t count = client->trailers_initialized ? client->trailers.count : 0;
        size_t index = 0;
        const janus_http_header_t *header;
        int result;

        if (client->h2->ended) {
            return 0;
        }
        if (count != 0) {
            fields = (janus_h2_header_field_t *)calloc(count, sizeof(*fields));
            if (fields == NULL) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying response trailers");
                return -ENOMEM;
            }
            for (header = client->trailers.head; header != NULL; header = header->next) {
                char *name;
                size_t name_index;

                name = (char *)janus_pool_alloc(client->pool, header->name_len);
                if (name == NULL) {
                    free(fields);
                    JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying trailer name");
                    return -ENOMEM;
                }
                for (name_index = 0; name_index < header->name_len; name_index++) {
                    unsigned char ch = (unsigned char)header->name[name_index];

                    if (ch >= 'A' && ch <= 'Z') {
                        ch = (unsigned char)(ch + ('a' - 'A'));
                    }
                    name[name_index] = (char)ch;
                }
                fields[index].name = name;
                fields[index].name_len = header->name_len;
                fields[index].value = header->value;
                fields[index].value_len = header->value_len;
                index++;
            }
        }
        result = janus_h2_response_end(client->h2, fields, count, error);
        free(fields);
        return result;
    }
    if (client->trailers_initialized) {
        const janus_http_header_t *trailer;

        for (trailer = client->trailers.head; trailer != NULL; trailer = trailer->next) {
            if (janus_http_response_add_trailer(client->http1, trailer->name, trailer->name_len,
                                                trailer->value, trailer->value_len) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to add client response trailer");
                return -EIO;
            }
        }
    }
    if (janus_http_response_end(client->http1) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to finish client response");
        return -EIO;
    }
    return janus_proxy_flush_client(client->io, client->output, error);
}

static int janus_proxy_stream_sink(void *context, const unsigned char *data, size_t length) {
    janus_proxy_sink_t *sink = (janus_proxy_sink_t *)context;

    return janus_proxy_client_write(sink->client, data, length, sink->error) == 0 ? 0 : -1;
}

static int janus_proxy_begin_http1(const janus_http_request_t *request,
                                   const janus_proxy_response_meta_t *meta,
                                   janus_proxy_client_t *client, bool *started_out,
                                   janus_error_t *error) {
    const janus_http_header_t *header;
    bool no_body_status = meta->status == 204 || meta->status == 304;
    int result;

    if (client->io != NULL) {
        janus_buffer_clear(client->output);
    }
    result = janus_http_response_init(client->http1, client->output, client->pool, request->version,
                                      request->keep_alive, client->head_only);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to initialize client response");
        return result;
    }
    if (janus_http_response_set_status(client->http1, meta->status) != 0) {
        JANUS_ERROR_SET(error, -EIO, "invalid client response status");
        return -EIO;
    }

    for (header = meta->headers.head; header != NULL; header = header->next) {
        if (janus_proxy_header_skip(header->name, header->name_len) ||
            janus_proxy_nominated(&meta->headers, header->name, header->name_len) ||
            janus_http_header_name_equals(header->name, header->name_len, "x-request-id")) {
            continue;
        }
        if (janus_http_response_add_header(client->http1, header->name, header->name_len,
                                           header->value, header->value_len) != 0) {
            JANUS_ERROR_SET(error, -EIO, "failed to copy upstream header");
            return -EIO;
        }
    }
    if (request->request_id != NULL &&
        janus_http_response_add_header(client->http1, "X-Request-ID", 12, request->request_id,
                                       request->request_id_len) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to add X-Request-ID response header");
        return -EIO;
    }

    if (!no_body_status) {
        if (client->head_only) {
            if (meta->has_content_length) {
                (void)janus_http_response_set_content_length(client->http1, meta->content_length);
            }
        } else if (meta->has_content_length) {
            (void)janus_http_response_set_content_length(client->http1, meta->content_length);
        } else if (request->version == JANUS_HTTP_VERSION_11) {
            (void)janus_http_response_use_chunked(client->http1);
        }
    }

    if (janus_http_response_send_headers(client->http1) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to write client response headers");
        return -EIO;
    }
    if (client->io != NULL && janus_proxy_flush_client(client->io, client->output, error) != 0) {
        *started_out = true;
        return -EIO;
    }
    *started_out = true;
    return 0;
}

static int janus_proxy_begin_h2(const janus_proxy_response_meta_t *meta,
                                janus_proxy_client_t *client, const char *request_id,
                                size_t request_id_len, bool *started_out, janus_error_t *error) {
    const janus_http_header_t *header;
    janus_h2_header_field_t *fields = NULL;
    size_t count = 0;
    size_t index = 0;
    size_t capacity;
    bool no_body_status = meta->status == 204 || meta->status == 304;
    bool end_stream = client->head_only || no_body_status;
    int result;

    for (header = meta->headers.head; header != NULL; header = header->next) {
        if (!janus_proxy_header_skip(header->name, header->name_len) &&
            !janus_proxy_nominated(&meta->headers, header->name, header->name_len) &&
            !janus_http_header_name_equals(header->name, header->name_len, "x-request-id")) {
            count++;
        }
    }
    capacity = count + (request_id != NULL ? 1u : 0u);
    if (capacity != 0) {
        fields = (janus_h2_header_field_t *)calloc(capacity, sizeof(*fields));
        if (fields == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying upstream headers");
            return -ENOMEM;
        }
    }
    for (header = meta->headers.head; header != NULL; header = header->next) {
        char *name;
        size_t name_index;

        if (janus_proxy_header_skip(header->name, header->name_len) ||
            janus_proxy_nominated(&meta->headers, header->name, header->name_len) ||
            janus_http_header_name_equals(header->name, header->name_len, "x-request-id")) {
            continue;
        }
        if (fields == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "missing HTTP/2 upstream header storage");
            return -ENOMEM;
        }
        name = (char *)janus_pool_alloc(client->pool, header->name_len);
        if (name == NULL) {
            free(fields);
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying upstream header name");
            return -ENOMEM;
        }
        for (name_index = 0; name_index < header->name_len; name_index++) {
            unsigned char ch = (unsigned char)header->name[name_index];

            name[name_index] = (char)(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
        }
        fields[index].name = name;
        fields[index].name_len = header->name_len;
        fields[index].value = header->value;
        fields[index].value_len = header->value_len;
        index++;
    }
    if (request_id != NULL) {
        static const char id_name[] = "x-request-id";

        fields[index].name = id_name;
        fields[index].name_len = sizeof(id_name) - 1u;
        fields[index].value = request_id;
        fields[index].value_len = request_id_len;
        index++;
    }
    client->no_body = no_body_status;
    result =
        janus_h2_response_send_headers(client->h2, meta->status, fields, index, end_stream, error);
    free(fields);
    if (result != 0) {
        return result;
    }
    *started_out = true;
    return 0;
}

static int janus_proxy_begin_client_response(const janus_http_request_t *request,
                                             const janus_proxy_response_meta_t *meta,
                                             janus_proxy_client_t *client, bool *started_out,
                                             janus_error_t *error) {
    client->head_only = request->method == JANUS_HTTP_METHOD_HEAD;
    if (client->h2 != NULL) {
        return janus_proxy_begin_h2(meta, client, request->request_id, request->request_id_len,
                                    started_out, error);
    }
    return janus_proxy_begin_http1(request, meta, client, started_out, error);
}
static int janus_proxy_stream_fixed(janus_io_t *upstream_io, janus_buffer_t *input,
                                    uint64_t remaining, janus_proxy_client_t *client,
                                    janus_error_t *error) {
    while (remaining > 0) {
        size_t length = janus_buffer_length(input);

        if (length == 0) {
            bool eof = false;
            int result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (result != 0) {
                return result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream body truncated");
                return -EIO;
            }
            continue;
        }

        {
            const unsigned char *data = janus_buffer_const_data(input);
            size_t take = length;

            if ((uint64_t)take > remaining) {
                take = (size_t)remaining;
            }
            if (janus_proxy_client_write(client, data, take, error) != 0) {
                return -EIO;
            }
            janus_buffer_consume(input, take);
            remaining -= (uint64_t)take;
        }
    }
    return 0;
}

static int janus_proxy_stream_chunked(janus_io_t *upstream_io, janus_buffer_t *input,
                                      janus_proxy_client_t *client, janus_error_t *error) {
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    janus_proxy_sink_t sink;

    janus_http_limits_defaults(&limits);
    limits.max_body_bytes = JANUS_HTTP_LIMIT_UNLIMITED;

    if (janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, client->pool) !=
        0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to initialize upstream body decoder");
        return -ENOMEM;
    }

    sink.client = client;
    sink.error = error;

    for (;;) {
        size_t consumed = 0;
        size_t length = janus_buffer_length(input);
        int result;

        if (length == 0) {
            bool eof = false;
            int read_result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (read_result != 0) {
                janus_http_body_decoder_destroy(&decoder);
                return read_result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream closed mid-chunk");
                janus_http_body_decoder_destroy(&decoder);
                return -EIO;
            }
            continue;
        }

        result = janus_http_body_decode(&decoder, janus_buffer_const_data(input), length, &consumed,
                                        janus_proxy_stream_sink, &sink);
        janus_buffer_consume(input, consumed);

        if (result == JANUS_HTTP_BODY_DONE) {
            const janus_http_headers_t *trailers = janus_http_body_trailers(&decoder);

            result = janus_proxy_client_add_trailers(client, trailers, error);
            janus_http_body_decoder_destroy(&decoder);
            return result;
        }
        if (result == JANUS_HTTP_BODY_ERROR) {
            JANUS_ERROR_SET(error, -EIO, "invalid upstream chunked body");
            janus_http_body_decoder_destroy(&decoder);
            return -EIO;
        }
        if (consumed == 0) {
            bool eof = false;
            int read_result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (read_result != 0) {
                janus_http_body_decoder_destroy(&decoder);
                return read_result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream closed mid-chunk");
                janus_http_body_decoder_destroy(&decoder);
                return -EIO;
            }
        }
    }
}

static int janus_proxy_stream_close(janus_io_t *upstream_io, janus_buffer_t *input,
                                    janus_proxy_client_t *client, janus_error_t *error) {
    for (;;) {
        size_t length = janus_buffer_length(input);

        if (length > 0) {
            if (janus_proxy_client_write(client, janus_buffer_const_data(input), length, error) !=
                0) {
                return -EIO;
            }
            janus_buffer_consume(input, length);
            continue;
        }

        {
            bool eof = false;
            int result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (result != 0) {
                return result;
            }
            if (eof) {
                return 0;
            }
        }
    }
}

static size_t janus_proxy_select_start(const janus_reverse_proxy_config_t *config,
                                       const char *peer) {
    size_t count = config->upstream_count;

    if (count == 0) {
        return 0;
    }
    if (config->lb_policy == JANUS_LB_IP_HASH) {
        uint64_t hash = 1469598103934665603ULL;
        const char *text = peer != NULL ? peer : "";

        while (*text != '\0') {
            hash ^= (uint64_t)(unsigned char)*text++;
            hash *= 1099511628211ULL;
        }
        return (size_t)(hash % (uint64_t)count);
    }

    if (config->lb_policy == JANUS_LB_WEIGHTED_ROUND_ROBIN) {
        uint64_t total_weight = 0;
        size_t index;
        unsigned int slot;

        for (index = 0; index < count; index++) {
            total_weight += config->upstreams[index].weight;
        }
        if (total_weight == 0) {
            total_weight = (uint64_t)count;
        }
        slot = atomic_fetch_add_explicit(&janus_proxy_round_robin, 1u, memory_order_relaxed);
        {
            uint64_t position = (uint64_t)slot % total_weight;

            for (index = 0; index < count; index++) {
                uint64_t weight = config->upstreams[index].weight;

                if (weight == 0) {
                    weight = 1;
                }
                if (position < weight) {
                    return index;
                }
                position -= weight;
            }
        }
        return 0;
    }

    {
        unsigned int slot =
            atomic_fetch_add_explicit(&janus_proxy_round_robin, 1u, memory_order_relaxed);

        if (config->lb_policy == JANUS_LB_RANDOM) {
            slot ^= slot << 13;
            slot ^= slot >> 17;
            slot ^= slot << 5;
        }
        return (size_t)(slot % (unsigned int)count);
    }
}

static int janus_proxy_connect_one(const janus_upstream_config_t *upstream, janus_socket_t *fd_out,
                                   void **tls_out, bool *from_pool_out, bool *h2_out,
                                   janus_error_t *error) {
    char connect_host[256];
    const char *host = upstream->host;
    janus_socket_t fd = JANUS_INVALID_SOCKET;
    janus_error_t local_error;
    int result;

    *tls_out = NULL;
    *h2_out = false;
    if (!upstream->h2c && janus_proxy_pool_acquire_usable(upstream, &fd, tls_out)) {
        *fd_out = fd;
        *from_pool_out = true;
        (void)janus_net_set_nodelay(fd, true);
        (void)janus_net_set_recv_timeout(fd, janus_proxy_runtime.io_timeout_ms);
        (void)janus_net_set_send_timeout(fd, janus_proxy_runtime.io_timeout_ms);
        return 0;
    }

    if (upstream->host_len >= 2u && upstream->host[0] == '[' &&
        upstream->host[upstream->host_len - 1u] == ']') {
        if (upstream->host_len - 1u > sizeof(connect_host)) {
            JANUS_ERROR_SET(error, -EINVAL, "upstream host name too long");
            return -EINVAL;
        }
        memcpy(connect_host, upstream->host + 1, upstream->host_len - 2u);
        connect_host[upstream->host_len - 2u] = '\0';
        host = connect_host;
    }

    janus_error_clear(&local_error);
    result = janus_net_connect(host, upstream->port, true, &fd, &local_error);
    if (result == -EINPROGRESS) {
        result = janus_net_wait_connected(fd, janus_proxy_runtime.connect_timeout_ms, &local_error);
    }
    if (result != 0) {
        janus_net_close(fd);
        JANUS_ERROR_SET(error, result, "upstream connect failed: %s", local_error.message);
        return result;
    }

    (void)janus_net_set_nonblocking(fd, false);
    (void)janus_net_set_nodelay(fd, true);
    (void)janus_net_set_recv_timeout(fd, janus_proxy_runtime.io_timeout_ms);
    (void)janus_net_set_send_timeout(fd, janus_proxy_runtime.io_timeout_ms);

    if (upstream->h2c) {
        *h2_out = true;
        *fd_out = fd;
        *from_pool_out = false;
        return 0;
    }

#if defined(JANUS_TLS)
    if (upstream->tls) {
        janus_tls_client_context_t *context = janus_proxy_tls_context_get(upstream->tls_verify);
        const char *server_name =
            upstream->tls_server_name != NULL ? upstream->tls_server_name : upstream->host;

        if (context == NULL) {
            janus_net_close(fd);
            JANUS_ERROR_SET(error, -EIO, "failed to initialize upstream TLS context");
            return -EIO;
        }
        janus_error_clear(&local_error);
        if (janus_tls_client_connect(context, fd, server_name, (janus_tls_connection_t **)tls_out,
                                     &local_error) != 0) {
            janus_net_close(fd);
            JANUS_ERROR_SET(error, -EIO, "upstream TLS handshake failed: %s", local_error.message);
            return -EIO;
        }
        {
            const char *alpn = NULL;
            size_t alpn_len = 0;

            if (janus_tls_connection_selected_alpn((janus_tls_connection_t *)*tls_out, &alpn,
                                                   &alpn_len) == 0 &&
                alpn_len == 2 && memcmp(alpn, "h2", 2) == 0) {
                *h2_out = true;
            }
        }
    }
#else
    if (upstream->tls) {
        janus_net_close(fd);
        JANUS_ERROR_SET(error, -ENOTSUP, "upstream TLS requires a TLS-enabled build");
        return -ENOTSUP;
    }
#endif

    *fd_out = fd;
    *from_pool_out = false;
    return 0;
}

static int janus_proxy_connect_upstreams(const janus_reverse_proxy_config_t *config,
                                         size_t start_index,
                                         const janus_upstream_config_t **upstream_out,
                                         janus_socket_t *fd_out, void **tls_out,
                                         bool *from_pool_out, bool *h2_out, janus_error_t *error) {
    size_t count = config->upstream_count;
    size_t attempt;
    int last_error = -EIO;
    bool any_available = false;

    for (attempt = 0; attempt < count; attempt++) {
        size_t index = (start_index + attempt) % count;
        const janus_upstream_config_t *upstream = &config->upstreams[index];
        bool from_pool = false;
        bool h2 = false;
        int result;

        if (!janus_proxy_health_available(upstream)) {
            continue;
        }
        any_available = true;

        result = janus_proxy_connect_one(upstream, fd_out, tls_out, &from_pool, &h2, error);
        if (result == 0) {
            *upstream_out = upstream;
            *from_pool_out = from_pool;
            *h2_out = h2;
            return 0;
        }
        last_error = result;
        janus_proxy_health_record(upstream, false);
    }

    if (!any_available) {
        JANUS_ERROR_SET(error, -EHOSTUNREACH, "no healthy upstreams available");
        return -EHOSTUNREACH;
    }
    JANUS_ERROR_SET(error, last_error, "all upstreams failed");
    return last_error;
}

static int janus_proxy_build_request(const janus_http_request_t *request,
                                     const janus_upstream_config_t *upstream,
                                     const unsigned char *body, size_t body_length,
                                     const janus_http_headers_t *trailers, const char *peer,
                                     bool client_tls, janus_buffer_t *output,
                                     janus_error_t *error) {
    const janus_http_header_t *header;
    const char *method = request->method_name;
    size_t method_len = request->method_len;
    bool chunked_body = trailers != NULL && trailers->count != 0;

    if (method == NULL) {
        method = janus_http_method_name(request->method);
        method_len = method != NULL ? strlen(method) : 0;
    }
    if (method == NULL || method_len == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "request has no method");
        return -EINVAL;
    }

    if (janus_buffer_append(output, method, method_len) != 0 ||
        janus_buffer_append(output, " ", 1) != 0) {
        goto overflow;
    }

    if (request->path != NULL && request->path_len > 0) {
        if (janus_buffer_append(output, request->path, request->path_len) != 0) {
            goto overflow;
        }
    } else if (janus_buffer_append(output, "/", 1) != 0) {
        goto overflow;
    }

    if (request->query != NULL && request->query_len > 0) {
        if (janus_buffer_append(output, "?", 1) != 0 ||
            janus_buffer_append(output, request->query, request->query_len) != 0) {
            goto overflow;
        }
    }

    if (janus_buffer_append(output, " HTTP/1.1\r\n", sizeof(" HTTP/1.1\r\n") - 1u) != 0) {
        goto overflow;
    }

    for (header = request->headers.head; header != NULL; header = header->next) {
        if (janus_proxy_header_skip(header->name, header->name_len) ||
            janus_proxy_nominated(&request->headers, header->name, header->name_len) ||
            (request->request_id != NULL &&
             janus_http_header_name_equals(header->name, header->name_len, "x-request-id"))) {
            continue;
        }
        if (!janus_http_header_name_valid(header->name, header->name_len,
                                          request->headers.allow_underscore) ||
            !janus_http_header_value_valid(header->value, header->value_len)) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid upstream request header");
            return -EINVAL;
        }
        if (janus_buffer_append(output, header->name, header->name_len) != 0 ||
            janus_buffer_append(output, ": ", sizeof(": ") - 1u) != 0 ||
            janus_buffer_append(output, header->value, header->value_len) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }
    if (request->request_id != NULL) {
        if (!janus_http_header_value_valid(request->request_id, request->request_id_len)) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid upstream request ID");
            return -EINVAL;
        }
        if (janus_buffer_append(output, "X-Request-ID: ", sizeof("X-Request-ID: ") - 1u) != 0 ||
            janus_buffer_append(output, request->request_id, request->request_id_len) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }

    if (janus_buffer_append(output, "Host: ", sizeof("Host: ") - 1u) != 0) {
        goto overflow;
    }
    if (request->host != NULL && request->host_len > 0) {
        if (janus_buffer_append(output, request->host, request->host_len) != 0) {
            goto overflow;
        }
    } else if (janus_buffer_append(output, upstream->host, upstream->host_len) != 0) {
        goto overflow;
    }
    if (janus_buffer_append(output, "\r\nConnection: keep-alive\r\n",
                            sizeof("\r\nConnection: keep-alive\r\n") - 1u) != 0) {
        goto overflow;
    }

    if (chunked_body) {
        if (janus_buffer_append(output, "Transfer-Encoding: chunked\r\n",
                                sizeof("Transfer-Encoding: chunked\r\n") - 1u) != 0) {
            goto overflow;
        }
    } else if (request->body_mode != JANUS_HTTP_BODY_NONE) {
        char content_length[32];
        int written = snprintf(content_length, sizeof(content_length), "Content-Length: %llu\r\n",
                               (unsigned long long)body_length);

        if (written < 0 || (size_t)written >= sizeof(content_length) ||
            janus_buffer_append(output, content_length, (size_t)written) != 0) {
            goto overflow;
        }
    }

    if (peer != NULL && peer[0] != '\0') {
        if (janus_buffer_append(output, "X-Forwarded-For: ", sizeof("X-Forwarded-For: ") - 1u) !=
                0 ||
            janus_buffer_append(output, peer, strlen(peer)) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }
    {
        const char *proto =
            client_tls ? "X-Forwarded-Proto: https\r\n" : "X-Forwarded-Proto: http\r\n";

        if (janus_buffer_append(output, proto, strlen(proto)) != 0) {
            goto overflow;
        }
    }
    if (request->host != NULL && request->host_len > 0) {
        if (janus_buffer_append(output, "X-Forwarded-Host: ", sizeof("X-Forwarded-Host: ") - 1u) !=
                0 ||
            janus_buffer_append(output, request->host, request->host_len) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }
    if (janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
        goto overflow;
    }
    if (chunked_body) {
        if (body_length > 0) {
            char chunk_size[32];
            int written = snprintf(chunk_size, sizeof(chunk_size), "%llx\r\n",
                                   (unsigned long long)body_length);

            if (written < 0 || (size_t)written >= sizeof(chunk_size) ||
                janus_buffer_append(output, chunk_size, (size_t)written) != 0 ||
                janus_buffer_append(output, body, body_length) != 0 ||
                janus_buffer_append(output, "\r\n", 2) != 0) {
                goto overflow;
            }
        }
        if (janus_buffer_append(output, "0\r\n", 3) != 0) {
            goto overflow;
        }
        for (header = trailers->head; header != NULL; header = header->next) {
            if (!janus_http_header_name_valid(header->name, header->name_len,
                                              trailers->allow_underscore) ||
                !janus_http_header_value_valid(header->value, header->value_len)) {
                JANUS_ERROR_SET(error, -EINVAL, "invalid upstream request trailer");
                return -EINVAL;
            }
            if (janus_buffer_append(output, header->name, header->name_len) != 0 ||
                janus_buffer_append(output, ": ", 2) != 0 ||
                janus_buffer_append(output, header->value, header->value_len) != 0 ||
                janus_buffer_append(output, "\r\n", 2) != 0) {
                goto overflow;
            }
        }
        if (janus_buffer_append(output, "\r\n", 2) != 0) {
            goto overflow;
        }
    } else if (body_length > 0 && janus_buffer_append(output, body, body_length) != 0) {
        goto overflow;
    }

    return 0;

overflow:
    JANUS_ERROR_SET(error, -EOVERFLOW, "out of memory building upstream request");
    return -EOVERFLOW;
}

static int janus_proxy_write_all(janus_io_t *io, const unsigned char *data, size_t length,
                                 janus_error_t *error) {
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(io, data + offset, length - offset, &written);

        if (result == 0 && written > 0) {
            offset += written;
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            JANUS_ERROR_SET(error, -ETIMEDOUT, "upstream write timed out");
            return -ETIMEDOUT;
        }
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "upstream write failed");
            return result;
        }
        JANUS_ERROR_SET(error, -EIO, "upstream write made no progress");
        return -EIO;
    }
    return 0;
}

static bool janus_proxy_method_idempotent(const janus_http_request_t *request) {
    switch (request->method) {
        case JANUS_HTTP_METHOD_GET:
        case JANUS_HTTP_METHOD_HEAD:
        case JANUS_HTTP_METHOD_PUT:
        case JANUS_HTTP_METHOD_DELETE:
        case JANUS_HTTP_METHOD_OPTIONS:
        case JANUS_HTTP_METHOD_TRACE:
            return true;
        default:
            return false;
    }
}

static int janus_http_proxy_request_impl(const janus_reverse_proxy_config_t *config,
                                         const janus_http_request_t *request,
                                         const unsigned char *body, size_t body_length,
                                         const janus_http_headers_t *trailers, const char *peer,
                                         janus_proxy_client_t *client, janus_logger_t *logger,
                                         int *status_out, bool *keep_alive_out, bool *started_out,
                                         janus_error_t *error) {
    const janus_upstream_config_t *upstream = NULL;
    janus_socket_t upstream_fd = JANUS_INVALID_SOCKET;
    void *upstream_tls = NULL;
    janus_io_t upstream_io;
    janus_buffer_t outgoing;
    janus_buffer_t input;
    janus_proxy_response_meta_t meta;
    janus_h2_client_response_t h2_response;
    bool h2_response_initialized = false;
    bool upstream_h2 = false;
    bool outgoing_initialized = false;
    bool input_initialized = false;
    bool no_body = false;
    bool success = false;
    bool idempotent;
    size_t start_index;
    uint32_t max_attempts;
    uint32_t attempt;
    int result = -EIO;

    (void)logger;

    if (config == NULL || request == NULL || client == NULL || client->output == NULL ||
        client->pool == NULL || (client->http1 == NULL && client->h2 == NULL) ||
        status_out == NULL || keep_alive_out == NULL || started_out == NULL ||
        config->upstream_count == 0 || config->upstreams == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid proxy arguments");
        return -EINVAL;
    }

    *started_out = false;
    *keep_alive_out = false;

    if (request->target_form == JANUS_HTTP_TARGET_FORM_AUTHORITY) {
        JANUS_ERROR_SET(error, -ENOTSUP, "CONNECT tunnelling is not implemented");
        return -ENOTSUP;
    }

    idempotent = janus_proxy_method_idempotent(request);
    start_index = janus_proxy_select_start(config, peer);
    max_attempts = idempotent ? 1u + config->retries : 1u;

    if (janus_buffer_init(&outgoing, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory building upstream request");
        return -ENOMEM;
    }
    outgoing_initialized = true;
    if (janus_buffer_init(&input, JANUS_PROXY_READ_CHUNK) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory reading upstream response");
        result = -ENOMEM;
        goto out;
    }
    input_initialized = true;

    for (attempt = 0; attempt < max_attempts; attempt++) {
        bool from_pool = false;
        size_t attempt_start = (start_index + (size_t)attempt) % config->upstream_count;

        if (attempt > 0) {
            uint32_t delay_ms = janus_proxy_retry_delay_ms(config, (size_t)attempt - 1u);

            if (delay_ms != 0) {
                janus_thread_sleep_ms(delay_ms);
            }
        }
        janus_buffer_clear(&outgoing);
        janus_buffer_clear(&input);
        upstream = NULL;
        upstream_h2 = false;

        result = janus_proxy_connect_upstreams(config, attempt_start, &upstream, &upstream_fd,
                                               &upstream_tls, &from_pool, &upstream_h2, error);
        if (result != 0) {
            break;
        }
        (void)from_pool;

        janus_io_init(&upstream_io, upstream_fd);
        janus_io_set_tls(&upstream_io, upstream_tls);
        if (upstream_h2) {
            janus_h2_client_response_init(&h2_response, client->pool);
            h2_response_initialized = true;
            result = janus_h2_client_request(&upstream_io, request,
                                             upstream->h2c ? "http" : "https", body, body_length,
                                             trailers, client->pool, &h2_response, error);
            if (result != 0) {
                janus_proxy_health_record(upstream, false);
                break;
            }
            janus_proxy_health_record(upstream, true);
            memset(&meta, 0, sizeof(meta));
            meta.status = h2_response.status;
            meta.headers = h2_response.headers;
            result = janus_proxy_begin_client_response(request, &meta, client, started_out, error);
            if (result != 0) {
                break;
            }
            no_body = request->method == JANUS_HTTP_METHOD_HEAD || meta.status == 204 ||
                      meta.status == 304;
            if (!no_body && janus_buffer_length(&h2_response.body) != 0) {
                result =
                    janus_proxy_client_write(client, janus_buffer_const_data(&h2_response.body),
                                             janus_buffer_length(&h2_response.body), error);
                if (result != 0) {
                    break;
                }
            }
            result = janus_proxy_client_add_trailers(client, &h2_response.trailers, error);
            if (result == 0) {
                result = janus_proxy_client_end(client, error);
            }
            if (result != 0) {
                break;
            }
            *status_out = meta.status;
            *keep_alive_out = false;
            success = true;
            result = 0;
            break;
        }

        result = janus_proxy_build_request(request, upstream, body, body_length, trailers, peer,
                                           client->client_tls, &outgoing, error);
        if (result != 0) {
            break;
        }
        result = janus_proxy_write_all(&upstream_io, janus_buffer_const_data(&outgoing),
                                       janus_buffer_length(&outgoing), error);
        if (result != 0) {
            janus_proxy_health_record(upstream, false);
            if (attempt + 1u < max_attempts) {
#if defined(JANUS_TLS)
                if (upstream_tls != NULL) {
                    janus_tls_connection_destroy((janus_tls_connection_t *)upstream_tls);
                    upstream_tls = NULL;
                }
#endif
                janus_net_close(upstream_fd);
                upstream_fd = JANUS_INVALID_SOCKET;
                continue;
            }
            break;
        }

        result = janus_proxy_read_headers(&upstream_io, &input, client->pool, &meta, error);
        if (result != 0) {
            janus_proxy_health_record(upstream, false);
            if (attempt + 1u < max_attempts) {
#if defined(JANUS_TLS)
                if (upstream_tls != NULL) {
                    janus_tls_connection_destroy((janus_tls_connection_t *)upstream_tls);
                    upstream_tls = NULL;
                }
#endif
                janus_net_close(upstream_fd);
                upstream_fd = JANUS_INVALID_SOCKET;
                continue;
            }
            break;
        }
        janus_proxy_health_record(upstream, true);

        result = janus_proxy_begin_client_response(request, &meta, client, started_out, error);
        if (result != 0) {
            break;
        }

        no_body =
            request->method == JANUS_HTTP_METHOD_HEAD || meta.status == 204 || meta.status == 304;
        if (!no_body) {
            if (meta.has_content_length) {
                result = janus_proxy_stream_fixed(&upstream_io, &input, meta.content_length, client,
                                                  error);
            } else if (meta.chunked) {
                result = janus_proxy_stream_chunked(&upstream_io, &input, client, error);
            } else {
                result = janus_proxy_stream_close(&upstream_io, &input, client, error);
            }
            if (result != 0) {
                janus_proxy_health_record(upstream, false);
                break;
            }
        }

        if (janus_proxy_client_end(client, error) != 0) {
            result = -EIO;
            break;
        }

        *status_out = meta.status;
        *keep_alive_out = client->http1 != NULL ? client->http1->keep_alive : true;
        success = true;
        result = 0;
        break;
    }

    if (janus_net_is_valid(upstream_fd)) {
        if (success && meta.keep_alive && !no_body && janus_buffer_length(&input) == 0) {
            janus_proxy_pool_release(upstream, upstream_fd, upstream_tls);
            upstream_tls = NULL;
        } else {
#if defined(JANUS_TLS)
            if (upstream_tls != NULL) {
                janus_tls_connection_destroy((janus_tls_connection_t *)upstream_tls);
                upstream_tls = NULL;
            }
#endif
            janus_net_close(upstream_fd);
        }
        upstream_fd = JANUS_INVALID_SOCKET;
    }

out:
    if (h2_response_initialized) {
        janus_h2_client_response_destroy(&h2_response);
    }
#if defined(JANUS_TLS)
    if (upstream_tls != NULL) {
        janus_tls_connection_destroy((janus_tls_connection_t *)upstream_tls);
    }
#endif
    if (janus_net_is_valid(upstream_fd)) {
        janus_net_close(upstream_fd);
    }
    if (input_initialized) {
        janus_buffer_free(&input);
    }
    if (outgoing_initialized) {
        janus_buffer_free(&outgoing);
    }
    return result;
}

int janus_http_proxy_request(const janus_reverse_proxy_config_t *config,
                             const janus_http_request_t *request, const unsigned char *body,
                             size_t body_length, const char *peer, janus_io_t *client_io,
                             janus_pool_t *client_pool, janus_buffer_t *client_output,
                             janus_logger_t *logger, int *status_out, bool *keep_alive_out,
                             bool *started_out, janus_error_t *error) {
    janus_http_response_t response;
    janus_proxy_client_t client;

    memset(&client, 0, sizeof(client));
    client.http1 = &response;
    client.io = client_io;
    client.output = client_output;
    client.pool = client_pool;
    client.client_tls = client_io != NULL && client_io->tls != NULL;
    return janus_http_proxy_request_impl(config, request, body, body_length, NULL, peer, &client,
                                         logger, status_out, keep_alive_out, started_out, error);
}

int janus_http_proxy_request_h2(const janus_reverse_proxy_config_t *config,
                                const janus_http_request_t *request, const unsigned char *body,
                                size_t body_length, const janus_http_headers_t *trailers,
                                const char *peer, janus_logger_t *logger,
                                janus_h2_response_t *client_response, int *status_out,
                                bool *keep_alive_out, bool *started_out, janus_error_t *error) {
    janus_proxy_client_t client;

    if (client_response == NULL || client_response->output == NULL || request == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 proxy arguments");
        return -EINVAL;
    }
    memset(&client, 0, sizeof(client));
    client.h2 = client_response;
    client.output = client_response->output;
    client.pool = request->pool;
    client.client_tls = request->scheme_len == 5 && memcmp(request->scheme, "https", 5) == 0;
    return janus_http_proxy_request_impl(config, request, body, body_length, trailers, peer,
                                         &client, logger, status_out, keep_alive_out, started_out,
                                         error);
}
typedef enum janus_proxy_async_state {
    JANUS_PROXY_ASYNC_CONNECTING = 0,
    JANUS_PROXY_ASYNC_TLS_HANDSHAKE,
    JANUS_PROXY_ASYNC_SENDING,
    JANUS_PROXY_ASYNC_READING_HEADERS,
    JANUS_PROXY_ASYNC_HEADERS,
    JANUS_PROXY_ASYNC_BODY,
    JANUS_PROXY_ASYNC_BODY_DONE,
    JANUS_PROXY_ASYNC_RETRY_WAIT,
    JANUS_PROXY_ASYNC_ERROR,
} janus_proxy_async_state_t;

#define JANUS_PROXY_ASYNC_BODY_BUFFER (64u * 1024u)
#define JANUS_PROXY_MAX_RETRY_DELAY_MS 60000u

struct janus_proxy_async {
    const janus_reverse_proxy_config_t *config;
    const janus_http_request_t *request;
    const unsigned char *body;
    size_t body_length;
    const janus_http_headers_t *trailers;
    const char *peer;
    bool client_tls;
    janus_pool_t *pool;
    janus_logger_t *logger;
    const janus_upstream_config_t *upstream;
    janus_socket_t fd;
    janus_io_t io;
    void *tls;
    bool tls_handshake_done;
    bool tls_want_write;
    janus_buffer_t outgoing;
    janus_buffer_t incoming;
    janus_buffer_t body_pending;
    janus_http_body_decoder_t decoder;
    janus_proxy_response_meta_t meta;
    janus_proxy_async_state_t state;
    unsigned int interim_responses;
    bool decoder_initialized;
    bool body_done;
    uint64_t body_remaining;
    bool idempotent;
    bool request_started;
    bool request_body_sent;
    bool response_headers_ready;
    bool retryable_error;
    uint64_t retry_at_ns;
    size_t attempt;
    size_t start_index;
    size_t max_attempts;
    bool is_h2;
    janus_h2_async_context_t *h2_context;
    janus_h2_async_session_t *h2_session;
    janus_h2_async_stream_t *h2_stream;
    uint64_t h2_generation;
};

static const char *janus_proxy_async_connect_host(const janus_upstream_config_t *upstream,
                                                  char *buffer, size_t capacity,
                                                  janus_error_t *error) {
    if (upstream->host_len >= 2u && upstream->host[0] == '[' &&
        upstream->host[upstream->host_len - 1u] == ']') {
        if (upstream->host_len - 1u > capacity) {
            JANUS_ERROR_SET(error, -EINVAL, "upstream host name too long");
            return NULL;
        }
        memcpy(buffer, upstream->host + 1, upstream->host_len - 2u);
        buffer[upstream->host_len - 2u] = '\0';
        return buffer;
    }
    return upstream->host;
}

static int janus_proxy_async_read_more(janus_proxy_async_t *async, bool *eof,
                                       janus_error_t *error) {
    unsigned char scratch[4096];
    size_t bytes_read = 0;
    int result = janus_io_read(&async->io, scratch, sizeof(scratch), &bytes_read);

    *eof = false;
    if (result != 0) {
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            return result;
        }
        JANUS_ERROR_SET(error, result, "async upstream read failed");
        return result;
    }
    if (bytes_read == 0) {
        *eof = true;
        return 0;
    }
    if (janus_buffer_append(&async->incoming, scratch, bytes_read) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering async response");
        return -ENOMEM;
    }
    return 0;
}

static int janus_proxy_async_body_sink(void *context, const unsigned char *data, size_t length) {
    janus_proxy_async_t *async = (janus_proxy_async_t *)context;

    return janus_buffer_append(&async->body_pending, data, length) == 0 ? 0 : -ENOMEM;
}

static int janus_proxy_async_setup_body(janus_proxy_async_t *async, janus_error_t *error) {
    if (async->request->method == JANUS_HTTP_METHOD_HEAD || async->meta.status == 204 ||
        async->meta.status == 304) {
        async->body_done = true;
        async->state = JANUS_PROXY_ASYNC_BODY_DONE;
        return 0;
    }
    if (async->meta.chunked) {
        janus_http_limits_t limits;

        janus_http_limits_defaults(&limits);
        limits.max_body_bytes = JANUS_HTTP_LIMIT_UNLIMITED;
        if (janus_http_body_decoder_init(&async->decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits,
                                         async->pool) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "failed to initialize async body decoder");
            return -ENOMEM;
        }
        async->decoder_initialized = true;
        async->state = JANUS_PROXY_ASYNC_BODY;
        return 0;
    }
    if (async->meta.has_content_length) {
        async->body_remaining = async->meta.content_length;
        if (async->body_remaining == 0) {
            async->body_done = true;
            async->state = JANUS_PROXY_ASYNC_BODY_DONE;
            return 0;
        }
    }
    async->state = JANUS_PROXY_ASYNC_BODY;
    return 0;
}

static int janus_proxy_async_pump_body(janus_proxy_async_t *async, bool readable,
                                       janus_error_t *error) {
    while (!async->body_done &&
           janus_buffer_length(&async->body_pending) < JANUS_PROXY_ASYNC_BODY_BUFFER) {
        size_t available = janus_buffer_length(&async->incoming);

        if (async->meta.chunked) {
            size_t consumed = 0;
            int result;

            if (available == 0) {
                bool eof = false;

                if (!readable) {
                    return 0;
                }
                result = janus_proxy_async_read_more(async, &eof, error);
                if (result == -EAGAIN || result == -ETIMEDOUT) {
                    return 0;
                }
                if (result != 0) {
                    return result;
                }
                if (eof) {
                    JANUS_ERROR_SET(error, -EIO, "async upstream closed mid-chunk");
                    return -EIO;
                }
                continue;
            }
            if (available >
                JANUS_PROXY_ASYNC_BODY_BUFFER - janus_buffer_length(&async->body_pending)) {
                available =
                    JANUS_PROXY_ASYNC_BODY_BUFFER - janus_buffer_length(&async->body_pending);
            }
            result =
                janus_http_body_decode(&async->decoder, janus_buffer_const_data(&async->incoming),
                                       available, &consumed, janus_proxy_async_body_sink, async);
            janus_buffer_consume(&async->incoming, consumed);
            if (result == JANUS_HTTP_BODY_DONE) {
                async->body_done = true;
                async->state = JANUS_PROXY_ASYNC_BODY_DONE;
                return 0;
            }
            if (result == JANUS_HTTP_BODY_ERROR) {
                JANUS_ERROR_SET(error, -EIO, "invalid async upstream chunked body");
                return -EIO;
            }
            if (consumed == 0) {
                bool eof = false;
                int read_result;

                if (!readable) {
                    return 0;
                }
                read_result = janus_proxy_async_read_more(async, &eof, error);
                if (read_result == -EAGAIN || read_result == -ETIMEDOUT) {
                    return 0;
                }
                if (read_result != 0) {
                    return read_result;
                }
                if (eof) {
                    JANUS_ERROR_SET(error, -EIO, "async upstream closed mid-chunk");
                    return -EIO;
                }
                continue;
            }
            continue;
        }

        if (async->meta.has_content_length) {
            if (async->body_remaining == 0) {
                async->body_done = true;
                async->state = JANUS_PROXY_ASYNC_BODY_DONE;
                return 0;
            }
            if (available != 0) {
                size_t take = available;
                size_t room =
                    JANUS_PROXY_ASYNC_BODY_BUFFER - janus_buffer_length(&async->body_pending);

                if ((uint64_t)take > async->body_remaining) {
                    take = (size_t)async->body_remaining;
                }
                if (take > room) {
                    take = room;
                }
                if (take == 0) {
                    return 0;
                }
                if (janus_buffer_append(&async->body_pending,
                                        janus_buffer_const_data(&async->incoming), take) != 0) {
                    JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering async body");
                    return -ENOMEM;
                }
                janus_buffer_consume(&async->incoming, take);
                async->body_remaining -= (uint64_t)take;
                if (async->body_remaining == 0) {
                    async->body_done = true;
                    async->state = JANUS_PROXY_ASYNC_BODY_DONE;
                    return 0;
                }
                continue;
            }
            {
                bool eof = false;
                int result;

                if (!readable) {
                    return 0;
                }
                result = janus_proxy_async_read_more(async, &eof, error);
                if (result == -EAGAIN || result == -ETIMEDOUT) {
                    return 0;
                }
                if (result != 0) {
                    return result;
                }
                if (eof) {
                    JANUS_ERROR_SET(error, -EIO, "async upstream body truncated");
                    return -EIO;
                }
            }
            continue;
        }

        if (available != 0) {
            size_t room = JANUS_PROXY_ASYNC_BODY_BUFFER - janus_buffer_length(&async->body_pending);
            size_t take = available < room ? available : room;

            if (take == 0) {
                return 0;
            }
            if (janus_buffer_append(&async->body_pending, janus_buffer_const_data(&async->incoming),
                                    take) != 0) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering async body");
                return -ENOMEM;
            }
            janus_buffer_consume(&async->incoming, take);
            continue;
        }
        {
            bool eof = false;
            int result;

            if (!readable) {
                return 0;
            }
            result = janus_proxy_async_read_more(async, &eof, error);
            if (result == -EAGAIN || result == -ETIMEDOUT) {
                return 0;
            }
            if (result != 0) {
                return result;
            }
            if (eof) {
                async->body_done = true;
                async->state = JANUS_PROXY_ASYNC_BODY_DONE;
                return 0;
            }
        }
    }
    return 0;
}
static bool janus_proxy_async_upstream_supported(const janus_upstream_config_t *upstream) {
#if !defined(JANUS_TLS)
    if (upstream->tls) {
        return false;
    }
#else
    (void)upstream;
#endif
    return true;
}

static int janus_proxy_async_try_upstream(janus_proxy_async_t *async, size_t index,
                                          janus_error_t *error) {
    const janus_upstream_config_t *upstream = &async->config->upstreams[index];
    char connect_host[256];
    const char *host;
    janus_error_t local_error;
    int result;

    if (!janus_proxy_health_available(upstream)) {
        JANUS_ERROR_SET(error, -EHOSTUNREACH, "upstream is marked down");
        return -EHOSTUNREACH;
    }
    if (!janus_proxy_async_upstream_supported(upstream)) {
        JANUS_ERROR_SET(error, -ENOTSUP, "upstream requires a TLS-enabled build");
        return -ENOTSUP;
    }

    if (upstream->h2c) {
        janus_h2_async_session_t *session;
        janus_h2_async_stream_t *stream = NULL;

        if (async->h2_context == NULL) {
            async->h2_context = janus_h2_async_context_get();
        }
        if (async->h2_context == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 async context");
            return -ENOMEM;
        }
        session = janus_h2_async_session_acquire(async->h2_context, upstream);
        if (session == NULL) {
            session = janus_h2_async_session_connect(async->h2_context, upstream, error);
            if (session == NULL) {
                janus_proxy_health_record(upstream, false);
                return error != NULL && error->code != 0 ? error->code : -EIO;
            }
        }
        result = janus_h2_async_session_start_stream(session, async->request, "http", async->body,
                                                     async->body_length, async->trailers,
                                                     async->pool, &stream, error);
        if (result != 0) {
            return result;
        }
        async->is_h2 = true;
        async->h2_session = session;
        async->h2_stream = stream;
        async->h2_generation = janus_h2_async_session_generation(session);
        async->upstream = upstream;
        async->state = JANUS_PROXY_ASYNC_SENDING;
        return 0;
    }
    if (upstream->tls) {
        janus_h2_async_session_t *session = NULL;

        if (async->h2_context == NULL) {
            async->h2_context = janus_h2_async_context_get();
        }
        if (async->h2_context != NULL) {
            session = janus_h2_async_session_acquire(async->h2_context, upstream);
        }
        if (session != NULL) {
            janus_h2_async_stream_t *stream = NULL;

            result = janus_h2_async_session_start_stream(
                session, async->request, "https", async->body, async->body_length, async->trailers,
                async->pool, &stream, error);
            if (result == 0) {
                async->is_h2 = true;
                async->h2_session = session;
                async->h2_stream = stream;
                async->h2_generation = janus_h2_async_session_generation(session);
                async->upstream = upstream;
                async->state = JANUS_PROXY_ASYNC_SENDING;
                return 0;
            }
        }
    }

    janus_buffer_clear(&async->outgoing);
    result = janus_proxy_build_request(async->request, upstream, async->body, async->body_length,
                                       async->trailers, async->peer, async->client_tls,
                                       &async->outgoing, error);
    if (result != 0) {
        return result;
    }
    host = janus_proxy_async_connect_host(upstream, connect_host, sizeof(connect_host), error);
    if (host == NULL) {
        return -EINVAL;
    }
    janus_error_clear(&local_error);
    result = janus_net_connect(host, upstream->port, true, &async->fd, &local_error);
    if (result != 0 && result != -EINPROGRESS) {
        if (janus_net_is_valid(async->fd)) {
            janus_net_close(async->fd);
            async->fd = JANUS_INVALID_SOCKET;
        }
        janus_proxy_health_record(upstream, false);
        JANUS_ERROR_SET(error, result, "async upstream connect failed: %s", local_error.message);
        return result;
    }
    (void)janus_net_set_nonblocking(async->fd, true);
    (void)janus_net_set_nodelay(async->fd, true);
    janus_io_init(&async->io, async->fd);
    async->upstream = upstream;
    async->state = JANUS_PROXY_ASYNC_CONNECTING;
    return 0;
}

static int janus_proxy_async_start_attempt(janus_proxy_async_t *async, janus_error_t *error) {
    size_t count = async->config->upstream_count;
    size_t base;
    size_t offset;
    int last_error = -EIO;

    if (count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "reverse_proxy has no upstreams");
        return -EINVAL;
    }
    base = (async->start_index + async->attempt) % count;
    for (offset = 0; offset < count; offset++) {
        size_t index = (base + offset) % count;
        int result = janus_proxy_async_try_upstream(async, index, error);

        if (result == 0) {
            return 0;
        }
        last_error = result;
    }
    JANUS_ERROR_SET(error, last_error, "no async upstream could be reached");
    return last_error;
}

static bool janus_proxy_async_can_retry(const janus_proxy_async_t *async) {
    if (async->response_headers_ready) {
        return false;
    }
    if (async->attempt + 1u >= async->max_attempts) {
        return false;
    }
    if (async->is_h2) {
        if (!async->retryable_error || async->h2_stream == NULL) {
            return false;
        }
        if (!async->idempotent && janus_h2_async_stream_body_bytes_sent(async->h2_stream) != 0) {
            return false;
        }
    } else if (async->request_started && !async->idempotent) {
        return false;
    }
    return true;
}

static void janus_proxy_async_release_connection(janus_proxy_async_t *async) {
    if (async->is_h2) {
        if (async->h2_stream != NULL) {
            janus_h2_async_session_release_stream(async->h2_stream);
        }
        async->h2_stream = NULL;
        async->h2_session = NULL;
        async->is_h2 = false;
        async->fd = JANUS_INVALID_SOCKET;
        return;
    }
#if defined(JANUS_TLS)
    if (async->io.tls != NULL) {
        janus_io_tls_destroy(&async->io);
    } else if (async->tls != NULL) {
        janus_tls_connection_destroy((janus_tls_connection_t *)async->tls);
    }
#endif
    async->tls = NULL;
    if (janus_net_is_valid(async->fd)) {
        janus_net_close(async->fd);
    }
    async->fd = JANUS_INVALID_SOCKET;
}

static void janus_proxy_async_prepare_retry(janus_proxy_async_t *async) {
    janus_proxy_async_release_connection(async);
    if (async->decoder_initialized) {
        janus_http_body_decoder_destroy(&async->decoder);
        async->decoder_initialized = false;
    }
    janus_buffer_clear(&async->outgoing);
    janus_buffer_clear(&async->incoming);
    janus_buffer_clear(&async->body_pending);
    memset(&async->meta, 0, sizeof(async->meta));
    async->state = JANUS_PROXY_ASYNC_ERROR;
    async->interim_responses = 0;
    async->body_done = false;
    async->body_remaining = 0;
    async->tls_handshake_done = false;
    async->tls_want_write = false;
    async->request_started = false;
    async->request_body_sent = false;
    async->response_headers_ready = false;
    async->retryable_error = false;
    async->retry_at_ns = 0;
    async->h2_generation = 0;
    async->attempt++;
}

static uint32_t janus_proxy_retry_delay_ms(const janus_reverse_proxy_config_t *config,
                                           size_t retry_index) {
    uint32_t delay = config->retry_delay_ms;

    if (delay == 0 || !config->retry_backoff) {
        return delay;
    }
    for (size_t index = 0; index < retry_index; index++) {
        if (delay >= JANUS_PROXY_MAX_RETRY_DELAY_MS / 2u) {
            return JANUS_PROXY_MAX_RETRY_DELAY_MS;
        }
        delay *= 2u;
    }
    return delay;
}

static int janus_proxy_async_schedule_retry(janus_proxy_async_t *async, janus_error_t *error) {
    uint32_t delay_ms = janus_proxy_retry_delay_ms(async->config, async->attempt);

    janus_proxy_async_prepare_retry(async);
    if (delay_ms == 0) {
        return janus_proxy_async_start_attempt(async, error);
    }
    async->state = JANUS_PROXY_ASYNC_RETRY_WAIT;
    async->retry_at_ns = janus_monotonic_ns() + ((uint64_t)delay_ms * 1000000ULL);
    return 0;
}

janus_proxy_async_t *janus_proxy_async_create(const janus_reverse_proxy_config_t *config,
                                              const janus_http_request_t *request,
                                              const unsigned char *body, size_t body_length,
                                              const janus_http_headers_t *trailers,
                                              const char *peer, bool client_tls, janus_pool_t *pool,
                                              janus_logger_t *logger, janus_error_t *error) {
    janus_proxy_async_t *async;

    if (config == NULL || request == NULL || pool == NULL || config->upstream_count == 0 ||
        config->upstreams == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async proxy arguments");
        return NULL;
    }
    async = (janus_proxy_async_t *)calloc(1, sizeof(*async));
    if (async == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating async proxy");
        return NULL;
    }
    async->config = config;
    async->request = request;
    async->body = body;
    async->body_length = body_length;
    async->trailers = trailers;
    async->peer = peer;
    async->client_tls = client_tls;
    async->pool = pool;
    async->logger = logger;
    async->fd = JANUS_INVALID_SOCKET;
    async->state = JANUS_PROXY_ASYNC_ERROR;
    async->idempotent = janus_proxy_method_idempotent(request);
    async->max_attempts = config->upstream_count + (async->idempotent ? config->retries : 0u);
    if (async->max_attempts < 1u) {
        async->max_attempts = 1u;
    }
    async->start_index = janus_proxy_select_start(config, peer);
    async->attempt = 0;
    if (janus_buffer_init(&async->outgoing, 512) != 0 ||
        janus_buffer_init(&async->incoming, 1024) != 0 ||
        janus_buffer_init(&async->body_pending, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory allocating async proxy buffers");
        janus_proxy_async_destroy(async);
        return NULL;
    }
    if (janus_proxy_async_start_attempt(async, error) != 0) {
        janus_proxy_async_destroy(async);
        return NULL;
    }
    return async;
}

void janus_proxy_async_destroy(janus_proxy_async_t *async) {
    if (async == NULL) {
        return;
    }
    janus_proxy_async_release_connection(async);
    if (async->decoder_initialized) {
        janus_http_body_decoder_destroy(&async->decoder);
    }
    janus_buffer_free(&async->body_pending);
    janus_buffer_free(&async->incoming);
    janus_buffer_free(&async->outgoing);
    free(async);
}

void *janus_proxy_async_h2_session(const janus_proxy_async_t *async) {
    return async != NULL && async->is_h2 ? (void *)async->h2_session : NULL;
}

bool janus_proxy_async_is_h2(const janus_proxy_async_t *async) {
    return async != NULL && async->is_h2;
}

janus_socket_t janus_proxy_async_fd(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return JANUS_INVALID_SOCKET;
    }
    if (async->is_h2) {
        return janus_h2_async_session_fd(async->h2_session);
    }
    return async->fd;
}

bool janus_proxy_async_want_read(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return false;
    }
    if (async->is_h2) {
        return janus_h2_async_session_want_read(async->h2_session);
    }
    if (async->state == JANUS_PROXY_ASYNC_READING_HEADERS ||
        async->state == JANUS_PROXY_ASYNC_TLS_HANDSHAKE) {
        return true;
    }
    return async->state == JANUS_PROXY_ASYNC_BODY && !async->body_done &&
           janus_buffer_length(&async->body_pending) < JANUS_PROXY_ASYNC_BODY_BUFFER &&
           janus_buffer_length(&async->incoming) == 0;
}

bool janus_proxy_async_want_write(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return false;
    }
    if (async->is_h2) {
        return janus_h2_async_session_want_write(async->h2_session);
    }
    if (async->state == JANUS_PROXY_ASYNC_TLS_HANDSHAKE) {
        return async->tls_want_write;
    }
    return async->state == JANUS_PROXY_ASYNC_CONNECTING ||
           async->state == JANUS_PROXY_ASYNC_SENDING;
}

#if defined(JANUS_TLS)
static int janus_proxy_async_adopt_h2(janus_proxy_async_t *async, janus_error_t *error) {
    janus_h2_async_session_t *session;
    janus_h2_async_stream_t *stream = NULL;
    int result;

    if (async->h2_context == NULL) {
        async->h2_context = janus_h2_async_context_get();
    }
    if (async->h2_context == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 async context");
        return -ENOMEM;
    }
    session = janus_h2_async_session_adopt(async->h2_context, async->upstream, async->fd,
                                           async->tls, error);
    async->tls = NULL;
    async->io.tls = NULL;
    async->fd = JANUS_INVALID_SOCKET;
    if (session == NULL) {
        return error != NULL && error->code != 0 ? error->code : -EIO;
    }
    result = janus_h2_async_session_start_stream(session, async->request, "https", async->body,
                                                 async->body_length, async->trailers, async->pool,
                                                 &stream, error);
    if (result != 0) {
        return result;
    }
    janus_buffer_clear(&async->outgoing);
    async->is_h2 = true;
    async->h2_session = session;
    async->h2_stream = stream;
    async->h2_generation = janus_h2_async_session_generation(session);
    async->state = JANUS_PROXY_ASYNC_SENDING;
    return 0;
}
#endif

static int janus_proxy_async_h2_step(janus_proxy_async_t *async, bool readable, bool writable,
                                     janus_error_t *error) {
    bool retryable = false;
    int result = 0;

    if (async->h2_stream == NULL || async->h2_session == NULL) {
        JANUS_ERROR_SET(error, -EIO, "HTTP/2 async proxy has no active stream");
        return -EIO;
    }
    result = janus_h2_async_session_step(async->h2_session, readable, writable, error);
    async->h2_generation = janus_h2_async_session_generation(async->h2_session);
    if (result != 0 && !janus_h2_async_stream_failed(async->h2_stream, NULL)) {
        async->retryable_error = true;
        return result;
    }
    if (janus_h2_async_stream_failed(async->h2_stream, &retryable)) {
        async->retryable_error = retryable;
        JANUS_ERROR_SET(error, -ECONNRESET, "HTTP/2 async upstream stream failed");
        return -ECONNRESET;
    }
    if (!async->response_headers_ready && janus_h2_async_stream_headers_ready(async->h2_stream)) {
        const janus_http_headers_t *headers = janus_h2_async_stream_headers(async->h2_stream);

        memset(&async->meta, 0, sizeof(async->meta));
        async->meta.status = janus_h2_async_stream_status(async->h2_stream);
        if (headers != NULL) {
            async->meta.headers = *headers;
        } else {
            janus_http_headers_init(&async->meta.headers, async->pool);
        }
        async->meta.upstream_version = JANUS_HTTP_VERSION_11;
        async->meta.keep_alive = true;
        async->response_headers_ready = true;
        janus_proxy_health_record(async->upstream, true);
    }
    return 0;
}

static int janus_proxy_async_h1_step(janus_proxy_async_t *async, bool readable, bool writable,
                                     janus_error_t *error) {
    if (async == NULL || async->state == JANUS_PROXY_ASYNC_ERROR) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async proxy state");
        return -EINVAL;
    }
    if (async->state == JANUS_PROXY_ASYNC_CONNECTING) {
        int result;

        if (!writable) {
            return 0;
        }
        result = janus_net_connect_finish(async->fd, error);
        if (result != 0) {
            janus_proxy_health_record(async->upstream, false);
            async->state = JANUS_PROXY_ASYNC_ERROR;
            return result;
        }
        if (async->upstream->tls) {
#if defined(JANUS_TLS)
            janus_tls_client_context_t *context =
                janus_proxy_tls_context_get(async->upstream->tls_verify);
            const char *server_name = async->upstream->tls_server_name != NULL
                                          ? async->upstream->tls_server_name
                                          : async->upstream->host;
            static const char *const upstream_alpn[] = {"h2", "http/1.1"};

            if (context == NULL) {
                async->state = JANUS_PROXY_ASYNC_ERROR;
                JANUS_ERROR_SET(error, -EIO, "failed to initialize async TLS context");
                return -EIO;
            }
            result = janus_tls_client_start(context, async->fd, server_name,
                                            (janus_tls_connection_t **)&async->tls, error);
            if (result == 0) {
                result = janus_tls_connection_set_alpn((janus_tls_connection_t *)async->tls,
                                                       upstream_alpn, 2, error);
            }
            if (result != 0) {
                janus_proxy_health_record(async->upstream, false);
                async->state = JANUS_PROXY_ASYNC_ERROR;
                return result;
            }
            async->tls_want_write = true;
            async->state = JANUS_PROXY_ASYNC_TLS_HANDSHAKE;
            return 0;
#else
            async->state = JANUS_PROXY_ASYNC_ERROR;
            JANUS_ERROR_SET(error, -ENOTSUP, "upstream TLS requires a TLS-enabled build");
            return -ENOTSUP;
#endif
        }
        async->state = JANUS_PROXY_ASYNC_SENDING;
    }
    if (async->state == JANUS_PROXY_ASYNC_TLS_HANDSHAKE) {
#if defined(JANUS_TLS)
        bool done = false;
        bool want_write = false;
        int result;

        if (!readable && !writable) {
            return 0;
        }
        result = janus_tls_client_handshake((janus_tls_connection_t *)async->tls, &done,
                                            &want_write, error);
        if (result != 0) {
            janus_proxy_health_record(async->upstream, false);
            async->state = JANUS_PROXY_ASYNC_ERROR;
            return result;
        }
        async->tls_want_write = want_write;
        if (!done) {
            return 0;
        }
        {
            const char *alpn = NULL;
            size_t alpn_len = 0;

            if (janus_tls_connection_selected_alpn((janus_tls_connection_t *)async->tls, &alpn,
                                                   &alpn_len) == 0 &&
                alpn_len == 2 && memcmp(alpn, "h2", 2) == 0) {
                int adopt_result = janus_proxy_async_adopt_h2(async, error);

                if (adopt_result == 0) {
                    return 0;
                }
                async->state = JANUS_PROXY_ASYNC_ERROR;
                return adopt_result;
            }
        }
        janus_io_set_tls(&async->io, async->tls);
        async->tls_handshake_done = true;
        async->state = JANUS_PROXY_ASYNC_SENDING;
#else
        async->state = JANUS_PROXY_ASYNC_ERROR;
        JANUS_ERROR_SET(error, -ENOTSUP, "upstream TLS requires a TLS-enabled build");
        return -ENOTSUP;
#endif
    }
    if (async->state == JANUS_PROXY_ASYNC_SENDING) {
        if (!writable) {
            return 0;
        }
        while (janus_buffer_length(&async->outgoing) != 0) {
            size_t written = 0;
            int result = janus_io_write(&async->io, janus_buffer_const_data(&async->outgoing),
                                        janus_buffer_length(&async->outgoing), &written);

            if (result == -EAGAIN || result == -ETIMEDOUT) {
                return 0;
            }
            if (result != 0 || written == 0) {
                int code = result != 0 ? result : -EIO;

                janus_proxy_health_record(async->upstream, false);
                async->state = JANUS_PROXY_ASYNC_ERROR;
                JANUS_ERROR_SET(error, code, "async upstream write failed");
                return code;
            }
            janus_buffer_consume(&async->outgoing, written);
            async->request_started = true;
        }
        async->request_body_sent = true;
        async->state = JANUS_PROXY_ASYNC_READING_HEADERS;
    }
    if (async->state == JANUS_PROXY_ASYNC_READING_HEADERS) {
        if (!readable) {
            return 0;
        }
        for (;;) {
            unsigned char scratch[4096];
            size_t bytes_read = 0;
            size_t length = janus_buffer_length(&async->incoming);
            size_t header_end;
            int result;

            if (length > janus_proxy_runtime.max_upstream_header_bytes) {
                async->state = JANUS_PROXY_ASYNC_ERROR;
                JANUS_ERROR_SET(error, -E2BIG, "async upstream header block too large");
                return -E2BIG;
            }
            header_end =
                janus_proxy_find_header_end(janus_buffer_const_data(&async->incoming), length);
            if (header_end == SIZE_MAX) {
                result = janus_io_read(&async->io, scratch, sizeof(scratch), &bytes_read);
                if (result == -EAGAIN || result == -ETIMEDOUT) {
                    return 0;
                }
                if (result != 0) {
                    janus_proxy_health_record(async->upstream, false);
                    async->state = JANUS_PROXY_ASYNC_ERROR;
                    JANUS_ERROR_SET(error, result, "async upstream read failed");
                    return result;
                }
                if (bytes_read == 0) {
                    janus_proxy_health_record(async->upstream, false);
                    async->state = JANUS_PROXY_ASYNC_ERROR;
                    JANUS_ERROR_SET(error, -EIO, "async upstream closed before headers");
                    return -EIO;
                }
                if (janus_buffer_append(&async->incoming, scratch, bytes_read) != 0) {
                    async->state = JANUS_PROXY_ASYNC_ERROR;
                    JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering async response");
                    return -ENOMEM;
                }
                continue;
            }

            result =
                janus_proxy_parse_headers(async->pool, janus_buffer_const_data(&async->incoming),
                                          header_end, &async->meta, error);
            if (result != 0) {
                if (result == -EIO) {
                    janus_metrics_record_upstream_protocol_error();
                }
                async->state = JANUS_PROXY_ASYNC_ERROR;
                return result;
            }
            janus_buffer_consume(&async->incoming, header_end + 4u);
            if (async->meta.status == 103) {
                if (async->interim_responses >= 8u) {
                    async->state = JANUS_PROXY_ASYNC_ERROR;
                    JANUS_ERROR_SET(error, -E2BIG, "too many upstream interim responses");
                    return -E2BIG;
                }
                async->interim_responses++;
                continue;
            }
            janus_proxy_health_record(async->upstream, true);
            async->response_headers_ready = true;
            async->state = JANUS_PROXY_ASYNC_HEADERS;
            result = janus_proxy_async_setup_body(async, error);
            if (result != 0) {
                async->state = JANUS_PROXY_ASYNC_ERROR;
                return result;
            }
            return janus_proxy_async_pump_body(async, false, error);
        }
    }
    if (async->state == JANUS_PROXY_ASYNC_BODY) {
        int result = janus_proxy_async_pump_body(async, readable, error);

        if (result != 0) {
            janus_proxy_health_record(async->upstream, false);
            async->state = JANUS_PROXY_ASYNC_ERROR;
        }
        return result;
    }
    return 0;
}

int janus_proxy_async_step(janus_proxy_async_t *async, bool readable, bool writable,
                           janus_error_t *error) {
    int result;

    if (async == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async proxy");
        return -EINVAL;
    }
    if (async->state == JANUS_PROXY_ASYNC_RETRY_WAIT) {
        if (janus_monotonic_ns() < async->retry_at_ns) {
            return 0;
        }
        async->state = JANUS_PROXY_ASYNC_ERROR;
        result = janus_proxy_async_start_attempt(async, error);
        if (result == 0) {
            janus_error_clear(error);
        }
        return result;
    }
    if (async->is_h2) {
        result = janus_proxy_async_h2_step(async, readable, writable, error);
    } else {
        result = janus_proxy_async_h1_step(async, readable, writable, error);
    }
    if (result != 0 && janus_proxy_async_can_retry(async)) {
        janus_error_t retry_error;

        janus_error_clear(&retry_error);
        if (janus_proxy_async_schedule_retry(async, &retry_error) == 0) {
            janus_error_clear(error);
            return 0;
        }
    }
    return result;
}

bool janus_proxy_async_headers_ready(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return false;
    }
    if (async->is_h2) {
        return janus_h2_async_stream_headers_ready(async->h2_stream);
    }
    return async->state == JANUS_PROXY_ASYNC_HEADERS || async->state == JANUS_PROXY_ASYNC_BODY ||
           async->state == JANUS_PROXY_ASYNC_BODY_DONE;
}

bool janus_proxy_async_response(const janus_proxy_async_t *async,
                                janus_proxy_async_response_t *response) {
    if (async == NULL || response == NULL || !janus_proxy_async_headers_ready(async)) {
        return false;
    }
    response->status = async->meta.status;
    response->headers = &async->meta.headers;
    response->version = async->meta.upstream_version;
    response->chunked = async->meta.chunked;
    response->has_content_length = async->meta.has_content_length;
    response->content_length = async->meta.content_length;
    response->keep_alive = async->meta.keep_alive;
    return true;
}

bool janus_proxy_async_has_buffered(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return false;
    }
    if (async->is_h2) {
        return janus_h2_async_stream_pending_body(async->h2_stream) != 0 ||
               janus_h2_async_stream_done(async->h2_stream);
    }
    return janus_buffer_length(&async->body_pending) != 0 ||
           janus_buffer_length(&async->incoming) != 0 ||
           async->state == JANUS_PROXY_ASYNC_BODY_DONE;
}

bool janus_proxy_async_body_done(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return false;
    }
    if (async->is_h2) {
        return janus_h2_async_stream_body_done(async->h2_stream);
    }
    return async->body_done && janus_buffer_length(&async->body_pending) == 0;
}

int janus_proxy_async_read_body(janus_proxy_async_t *async, void *buffer, size_t capacity,
                                size_t *produced, bool *done, janus_error_t *error) {
    size_t length;

    if (async == NULL || produced == NULL || done == NULL || (capacity != 0 && buffer == NULL)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async body read arguments");
        return -EINVAL;
    }
    if (async->is_h2) {
        return janus_h2_async_stream_read_body(async->h2_stream, buffer, capacity, produced, done,
                                               error);
    }
    *produced = 0;
    *done = false;
    length = janus_buffer_length(&async->body_pending);
    if (length != 0 && capacity != 0) {
        size_t take = length < capacity ? length : capacity;

        memcpy(buffer, janus_buffer_const_data(&async->body_pending), take);
        janus_buffer_consume(&async->body_pending, take);
        *produced = take;
    }
    *done = async->body_done && janus_buffer_length(&async->body_pending) == 0;
    return 0;
}

const janus_http_headers_t *janus_proxy_async_trailers(const janus_proxy_async_t *async) {
    if (async == NULL) {
        return NULL;
    }
    if (async->is_h2) {
        return janus_h2_async_stream_trailers(async->h2_stream);
    }
    if (!async->decoder_initialized) {
        return NULL;
    }
    return janus_http_body_trailers(&async->decoder);
}
int janus_proxy_async_begin_http1(janus_proxy_async_t *async, const janus_http_request_t *request,
                                  janus_http_response_t *response, janus_buffer_t *output,
                                  janus_pool_t *pool, bool *started_out, janus_error_t *error) {
    janus_proxy_client_t client;

    if (async == NULL || request == NULL || response == NULL || output == NULL || pool == NULL ||
        started_out == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async HTTP/1.1 response arguments");
        return -EINVAL;
    }
    memset(&client, 0, sizeof(client));
    client.http1 = response;
    client.output = output;
    client.pool = pool;
    client.head_only = request->method == JANUS_HTTP_METHOD_HEAD;
    *started_out = false;
    return janus_proxy_begin_http1(request, &async->meta, &client, started_out, error);
}

int janus_proxy_async_send_h2_headers(janus_proxy_async_t *async, janus_h2_response_t *response,
                                      bool head_only, bool *started_out, janus_error_t *error) {
    janus_proxy_client_t client;

    if (async == NULL || response == NULL || started_out == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async H2 response arguments");
        return -EINVAL;
    }
    memset(&client, 0, sizeof(client));
    client.h2 = response;
    client.head_only = head_only;
    client.pool = async->pool;
    return janus_proxy_begin_h2(
        &async->meta, &client, async->request != NULL ? async->request->request_id : NULL,
        async->request != NULL ? async->request->request_id_len : 0, started_out, error);
}

int janus_proxy_async_end_h2(janus_proxy_async_t *async, janus_h2_response_t *response,
                             janus_error_t *error) {
    const janus_http_headers_t *trailers;
    janus_h2_header_field_t *fields = NULL;
    size_t count = 0;
    size_t index = 0;
    const janus_http_header_t *header;
    int result;

    if (async == NULL || response == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async H2 end arguments");
        return -EINVAL;
    }
    trailers = janus_proxy_async_trailers(async);
    if (trailers != NULL) {
        for (header = trailers->head; header != NULL; header = header->next) {
            if (!janus_proxy_header_skip(header->name, header->name_len) &&
                !janus_proxy_nominated(trailers, header->name, header->name_len)) {
                count++;
            }
        }
    }
    if (count != 0) {
        fields = (janus_h2_header_field_t *)calloc(count, sizeof(*fields));
        if (fields == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying async trailers");
            return -ENOMEM;
        }
        for (header = trailers->head; header != NULL; header = header->next) {
            char *name;
            size_t name_index;

            if (janus_proxy_header_skip(header->name, header->name_len) ||
                janus_proxy_nominated(trailers, header->name, header->name_len)) {
                continue;
            }
            name = (char *)janus_pool_alloc(async->pool, header->name_len);
            if (name == NULL) {
                free(fields);
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying async trailer name");
                return -ENOMEM;
            }
            for (name_index = 0; name_index < header->name_len; name_index++) {
                unsigned char ch = (unsigned char)header->name[name_index];

                name[name_index] = (char)(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
            }
            fields[index].name = name;
            fields[index].name_len = header->name_len;
            fields[index].value = header->value;
            fields[index].value_len = header->value_len;
            index++;
        }
    }
    result = janus_h2_response_end(response, fields, count, error);
    free(fields);
    return result;
}
static int janus_proxy_health_probe(const janus_upstream_config_t *upstream, const char *uri,
                                    size_t uri_len, uint32_t timeout_ms, janus_error_t *error) {
    char connect_host[256];
    char request[4096];
    unsigned char response[4096];
    const char *host = upstream->host;
    janus_socket_t fd = JANUS_INVALID_SOCKET;
    void *tls = NULL;
    janus_io_t io;
    janus_error_t local_error;
    size_t used = 0;
    int written;
    int result;

    if (upstream->host_len >= 2u && upstream->host[0] == '[' &&
        upstream->host[upstream->host_len - 1u] == ']') {
        if (upstream->host_len - 1u > sizeof(connect_host)) {
            JANUS_ERROR_SET(error, -EINVAL, "health probe host too long");
            return -EINVAL;
        }
        memcpy(connect_host, upstream->host + 1, upstream->host_len - 2u);
        connect_host[upstream->host_len - 2u] = '\0';
        host = connect_host;
    }

    janus_error_clear(&local_error);
    result = janus_net_connect(host, upstream->port, true, &fd, &local_error);
    if (result == -EINPROGRESS) {
        result = janus_net_wait_connected(fd, timeout_ms, &local_error);
    }
    if (result != 0) {
        janus_net_close(fd);
        JANUS_ERROR_SET(error, result, "health probe connect failed: %s", local_error.message);
        return result;
    }

    (void)janus_net_set_nonblocking(fd, false);
    (void)janus_net_set_nodelay(fd, true);
    (void)janus_net_set_recv_timeout(fd, timeout_ms);
    (void)janus_net_set_send_timeout(fd, timeout_ms);

#if defined(JANUS_TLS)
    if (upstream->tls) {
        janus_tls_client_context_t *context = janus_proxy_tls_context_get(upstream->tls_verify);
        const char *server_name =
            upstream->tls_server_name != NULL ? upstream->tls_server_name : upstream->host;

        if (context == NULL) {
            janus_net_close(fd);
            JANUS_ERROR_SET(error, -EIO, "failed to initialize health TLS context");
            return -EIO;
        }
        janus_error_clear(&local_error);
        if (janus_tls_client_connect(context, fd, server_name, (janus_tls_connection_t **)&tls,
                                     &local_error) != 0) {
            janus_net_close(fd);
            JANUS_ERROR_SET(error, -EIO, "health TLS handshake failed: %s", local_error.message);
            return -EIO;
        }
    }
#else
    if (upstream->tls) {
        janus_net_close(fd);
        JANUS_ERROR_SET(error, -ENOTSUP, "upstream TLS requires a TLS-enabled build");
        return -ENOTSUP;
    }
#endif

    written = snprintf(request, sizeof(request),
                       "GET %.*s HTTP/1.1\r\nHost: %.*s\r\nConnection: close\r\n"
                       "User-Agent: janus-health\r\n\r\n",
                       (int)uri_len, uri, (int)upstream->address_len, upstream->address);
    if (written < 0 || (size_t)written >= sizeof(request)) {
#if defined(JANUS_TLS)
        if (tls != NULL) {
            janus_tls_connection_destroy((janus_tls_connection_t *)tls);
        }
#endif
        janus_net_close(fd);
        JANUS_ERROR_SET(error, -E2BIG, "health probe request too long");
        return -E2BIG;
    }

    janus_io_init(&io, fd);
    janus_io_set_tls(&io, tls);
    result =
        janus_proxy_write_all(&io, (const unsigned char *)request, (size_t)written, &local_error);
    if (result == 0) {
        for (;;) {
            size_t bytes_read = 0;

            janus_error_clear(&local_error);
            result = janus_io_read(&io, response + used, sizeof(response) - used, &bytes_read);
            if (result != 0) {
                break;
            }
            if (bytes_read == 0) {
                result = -ECONNRESET;
                break;
            }
            used += bytes_read;
            if (memchr(response, '\n', used) != NULL || used == sizeof(response)) {
                break;
            }
        }
    }

#if defined(JANUS_TLS)
    if (tls != NULL) {
        janus_tls_connection_destroy((janus_tls_connection_t *)tls);
    }
#endif
    janus_net_close(fd);

    if (result != 0) {
        JANUS_ERROR_SET(error, result, "health probe failed: %s", local_error.message);
        return result;
    }

    {
        const unsigned char *space;
        int status = 0;
        size_t index;

        if (used < 12u || memcmp(response, "HTTP/1.", 7) != 0) {
            JANUS_ERROR_SET(error, -EIO, "health probe returned an invalid status line");
            return -EIO;
        }
        space = (const unsigned char *)memchr(response, ' ', used);
        if (space == NULL || (size_t)(space - response) + 4u > used) {
            JANUS_ERROR_SET(error, -EIO, "health probe returned an invalid status line");
            return -EIO;
        }
        for (index = 1; index <= 3u; index++) {
            unsigned char byte = space[index];

            if (byte < '0' || byte > '9') {
                JANUS_ERROR_SET(error, -EIO, "health probe returned an invalid status code");
                return -EIO;
            }
            status = (status * 10) + (int)(byte - '0');
        }
        if (status < 200 || status >= 400) {
            JANUS_ERROR_SET(error, -EIO, "health probe status %d", status);
            return -EIO;
        }
    }

    return 0;
}

static int janus_proxy_health_main(void *argument) {
    (void)argument;

    while (!atomic_load_explicit(&janus_proxy_health_stop, memory_order_acquire)) {
        janus_proxy_health_target_t *target;
        uint64_t now = janus_monotonic_ns();
        uint64_t wait_ns = 500000000ULL;

        for (target = janus_proxy_health_targets; target != NULL; target = target->next) {
            if (now >= target->next_probe_ns) {
                janus_error_t probe_error;
                int ok;

                janus_error_clear(&probe_error);
                ok = janus_proxy_health_probe(target->upstream, target->uri, target->uri_len,
                                              target->timeout_ms, &probe_error) == 0;
                janus_proxy_health_probe_active = true;
                janus_proxy_health_record(target->upstream, ok);
                janus_proxy_health_probe_active = false;
                if (ok != target->last_state) {
                    if (janus_proxy_health_logger != NULL) {
                        if (ok) {
                            JANUS_LOG_INFO(
                                janus_proxy_health_logger, "health", "upstream %.*s is healthy",
                                (int)target->upstream->address_len, target->upstream->address);
                        } else {
                            JANUS_LOG_WARN(janus_proxy_health_logger, "health",
                                           "upstream %.*s failed health check: %s",
                                           (int)target->upstream->address_len,
                                           target->upstream->address, probe_error.message);
                        }
                    }
                    target->last_state = ok;
                }
                target->next_probe_ns =
                    janus_monotonic_ns() + ((uint64_t)target->interval_ms * 1000000ULL);
            }
            if (target->next_probe_ns > now) {
                uint64_t remaining = target->next_probe_ns - now;

                if (remaining < wait_ns) {
                    wait_ns = remaining;
                }
            } else {
                wait_ns = 10000000ULL;
            }
        }

        {
            uint32_t sleep_ms = (uint32_t)((wait_ns + 999999ULL) / 1000000ULL);

            if (sleep_ms > 500u) {
                sleep_ms = 500u;
            }
            if (sleep_ms == 0u) {
                sleep_ms = 10u;
            }
            janus_thread_sleep_ms(sleep_ms);
        }
    }

    return 0;
}

static void janus_proxy_health_targets_free(void) {
    janus_proxy_health_target_t *target = janus_proxy_health_targets;

    janus_proxy_health_targets = NULL;
    while (target != NULL) {
        janus_proxy_health_target_t *next = target->next;

        free(target);
        target = next;
    }
}

int janus_http_proxy_start_health(const janus_config_t *config, janus_logger_t *logger,
                                  janus_error_t *error) {
    size_t server_index;

    if (config == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "config is NULL");
        return -EINVAL;
    }

    janus_http_proxy_stop_health();
    janus_proxy_health_logger = logger;

    for (server_index = 0; server_index < config->http.server_count; server_index++) {
        const janus_server_config_t *server = &config->http.servers[server_index];
        size_t route_index;

        for (route_index = 0; route_index < server->route_count; route_index++) {
            const janus_route_config_t *route = &server->routes[route_index];
            size_t handler_index;

            for (handler_index = 0; handler_index < route->handler_count; handler_index++) {
                const janus_handler_config_t *handler = &route->handlers[handler_index];
                const janus_reverse_proxy_config_t *proxy;
                size_t upstream_index;

                if (handler->type != JANUS_HANDLER_REVERSE_PROXY) {
                    continue;
                }
                proxy = &handler->as.reverse_proxy;
                if (proxy->health_uri == NULL || proxy->health_uri_len == 0) {
                    continue;
                }
                for (upstream_index = 0; upstream_index < proxy->upstream_count; upstream_index++) {
                    janus_proxy_health_target_t *target =
                        (janus_proxy_health_target_t *)calloc(1, sizeof(*target));

                    if (target == NULL) {
                        janus_proxy_health_targets_free();
                        janus_proxy_health_logger = NULL;
                        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating health targets");
                        return -ENOMEM;
                    }
                    target->upstream = &proxy->upstreams[upstream_index];
                    target->uri = proxy->health_uri;
                    target->uri_len = proxy->health_uri_len;
                    target->interval_ms = proxy->health_interval_ms;
                    target->timeout_ms = proxy->health_timeout_ms;
                    target->next_probe_ns = janus_monotonic_ns();
                    target->next = janus_proxy_health_targets;
                    janus_proxy_health_targets = target;
                }
            }
        }
    }

    if (janus_proxy_health_targets == NULL) {
        janus_proxy_health_logger = NULL;
        return 0;
    }

    atomic_store_explicit(&janus_proxy_health_stop, false, memory_order_release);
    if (janus_thread_create(&janus_proxy_health_thread, janus_proxy_health_main, NULL) != 0) {
        janus_proxy_health_targets_free();
        janus_proxy_health_logger = NULL;
        JANUS_ERROR_SET(error, -EIO, "failed to start health monitor");
        return -EIO;
    }
    janus_proxy_health_running = true;
    return 0;
}

void janus_http_proxy_stop_health(void) {
    if (!janus_proxy_health_running) {
        return;
    }

    atomic_store_explicit(&janus_proxy_health_stop, true, memory_order_release);
    (void)janus_thread_join(&janus_proxy_health_thread);
    janus_proxy_health_running = false;
    janus_proxy_health_logger = NULL;
    janus_proxy_health_targets_free();
}
