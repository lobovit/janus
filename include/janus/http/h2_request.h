/*
 * h2_request.h - Translate decoded HTTP/2 header fields into a request.
 *
 * Pseudo-headers are validated in the order required by RFC 9113. The
 * resulting request points into the caller's pool and can be used by the
 * router and proxy without reparsing HPACK data.
 */
#ifndef JANUS_HTTP_H2_REQUEST_H
#define JANUS_HTTP_H2_REQUEST_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/core/error.h"
#include "janus/http/h2.h"
#include "janus/http/limits.h"
#include "janus/http/request.h"

int janus_h2_request_from_headers(const janus_h2_header_field_t *fields, size_t count,
                                  bool end_stream, const janus_http_limits_t *limits,
                                  janus_http_request_t *request, janus_error_t *error);

#endif /* JANUS_HTTP_H2_REQUEST_H */
