/*
 * caddyfile.h - Caddyfile-like adapter that emits canonical JSON.
 */
#ifndef JANUS_CONFIG_CADDYFILE_H
#define JANUS_CONFIG_CADDYFILE_H

#include <stddef.h>

#include "janus/config/json.h"
#include "janus/core/buffer.h"
#include "janus/core/error.h"

/**
 * janus_caddyfile_to_json - Adapt Caddyfile-like text into a JSON document.
 * @text: input text.
 * @length: input length.
 * @limits: JSON limits applied to the produced document.
 * @output: destination buffer (appended).
 * @error: optional error context.
 *
 * Supported subset: optional global block with `admin`, `log`, `workers`,
 * `limits`, `timeouts` and `proxy`, then site blocks with `tls`, `respond` and
 * `reverse_proxy` directives. `reverse_proxy` upstreams may use `https://` to
 * enable upstream TLS.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_caddyfile_to_json(const char *text, size_t length, const janus_json_limits_t *limits,
                            janus_buffer_t *output, janus_error_t *error);

#endif /* JANUS_CONFIG_CADDYFILE_H */
