/*
 * limits.h - HTTP parsing limits.
 *
 * Every limit is explicit. Use JANUS_HTTP_LIMIT_UNLIMITED when a limit is
 * intentionally disabled; zero is treated as a real zero value, not as
 * "unlimited", to avoid silent misconfiguration.
 */
#ifndef JANUS_HTTP_LIMITS_H
#define JANUS_HTTP_LIMITS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define JANUS_HTTP_LIMIT_UNLIMITED SIZE_MAX

typedef struct janus_http_limits {
    size_t max_request_line;
    size_t max_uri_length;
    size_t max_header_line;
    size_t max_header_bytes;
    size_t max_header_count;
    size_t max_method_length;
    size_t max_host_length;
    size_t max_body_bytes;
    size_t max_chunk_line;
    size_t max_trailer_bytes;
    size_t max_trailer_count;
    uint32_t h2_settings_timeout_ms;
    uint32_t h2_idle_timeout_ms;
    bool allow_underscore_headers;
    bool merge_slashes;
} janus_http_limits_t;

void janus_http_limits_defaults(janus_http_limits_t *limits);

#endif /* JANUS_HTTP_LIMITS_H */
