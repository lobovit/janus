/*
 * h2_serve.h - Serve one HTTP/2 connection over janus_io.
 */
#ifndef JANUS_HTTP_H2_SERVE_H
#define JANUS_HTTP_H2_SERVE_H

#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
int janus_h2_serve(const janus_router_t *router, janus_io_t *io, const char *peer,
                   janus_logger_t *logger, const janus_http_limits_t *limits, janus_error_t *error);
int janus_h2_serve_prefix(const janus_router_t *router, janus_io_t *io, const char *peer,
                          janus_logger_t *logger, const janus_http_limits_t *limits,
                          const unsigned char *prefix, size_t prefix_length, janus_error_t *error);

#endif /* JANUS_HTTP_H2_SERVE_H */
