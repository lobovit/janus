/*
 * uri.h - Strict request-target and Host parsing.
 *
 * The parser rejects fragments, control bytes, invalid percent escapes and
 * ambiguous authority forms. Paths are percent-decoded, dot-segments are
 * removed, and attempts to escape the root are rejected. This is the single
 * place where path traversal protection is enforced.
 */
#ifndef JANUS_HTTP_URI_H
#define JANUS_HTTP_URI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/error.h"
#include "janus/core/mem_pool.h"
#include "janus/http/limits.h"
#include "janus/http/method.h"

enum janus_http_target_form {
    JANUS_HTTP_TARGET_FORM_ORIGIN = 0,
    JANUS_HTTP_TARGET_FORM_ABSOLUTE,
    JANUS_HTTP_TARGET_FORM_AUTHORITY,
    JANUS_HTTP_TARGET_FORM_ASTERISK,
};

typedef struct janus_http_uri {
    enum janus_http_target_form form;
    const char *raw;
    size_t raw_len;
    const char *scheme;
    size_t scheme_len;
    const char *host;
    size_t host_len;
    uint16_t port;
    bool has_port;
    const char *path;
    size_t path_len;
    const char *query;
    size_t query_len;
} janus_http_uri_t;

/**
 * janus_http_uri_parse - Parse and normalize a request target.
 * @uri: output structure (zeroed on failure).
 * @target: raw request target.
 * @target_len: target length.
 * @method: request method (authority-form is valid only for CONNECT).
 * @limits: parsing limits.
 * @pool: allocation pool for all output strings.
 * @err: optional error context.
 *
 * Return: 0 on success, -EINVAL on malformed input, -E2BIG when a limit is
 * exceeded, -ENOMEM on allocation failure.
 */
int janus_http_uri_parse(janus_http_uri_t *uri, const char *target, size_t target_len,
                         enum janus_http_method method, const janus_http_limits_t *limits,
                         janus_pool_t *pool, janus_error_t *err);

/**
 * janus_http_validate_host - Validate and lowercase a Host value.
 * @host: host bytes, optionally including a port.
 * @host_len: host length.
 * @limits: parsing limits.
 * @pool: allocation pool for the lowercased host.
 * @out_host: receives the pooled lowercased host.
 * @out_host_len: receives the host length.
 * @out_port: receives the parsed port.
 * @out_has_port: receives whether an explicit port was present.
 * @err: optional error context.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_http_validate_host(const char *host, size_t host_len, const janus_http_limits_t *limits,
                             janus_pool_t *pool, const char **out_host, size_t *out_host_len,
                             uint16_t *out_port, bool *out_has_port, janus_error_t *err);

#endif /* JANUS_HTTP_URI_H */
