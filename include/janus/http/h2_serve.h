/*
 * h2_serve.h - Serve HTTP/2 connections over janus_io.
 */
#ifndef JANUS_HTTP_H2_SERVE_H
#define JANUS_HTTP_H2_SERVE_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
#include "janus/platform/poll.h"

typedef struct janus_h2_serve_conn janus_h2_serve_conn_t;

int janus_h2_serve(const janus_router_t *router, janus_io_t *io, const char *peer,
                   janus_logger_t *logger, const janus_http_limits_t *limits, janus_error_t *error);
int janus_h2_serve_prefix(const janus_router_t *router, janus_io_t *io, const char *peer,
                          janus_logger_t *logger, const janus_http_limits_t *limits,
                          const unsigned char *prefix, size_t prefix_length, janus_error_t *error);

janus_h2_serve_conn_t *janus_h2_serve_conn_create(const janus_router_t *router, janus_io_t *io,
                                                  const char *peer, janus_logger_t *logger,
                                                  const janus_http_limits_t *limits,
                                                  const unsigned char *prefix, size_t prefix_length,
                                                  janus_error_t *error);
void janus_h2_serve_conn_destroy(janus_h2_serve_conn_t *conn);
void janus_h2_serve_conn_set_strict_sni(janus_h2_serve_conn_t *conn, bool strict_sni);
size_t janus_h2_serve_conn_poll(janus_h2_serve_conn_t *conn, janus_poll_entry_t *entries,
                                size_t capacity);
int janus_h2_serve_conn_step(janus_h2_serve_conn_t *conn, const janus_poll_entry_t *entries,
                             size_t count, janus_error_t *error);
int janus_h2_serve_conn_timeout(const janus_h2_serve_conn_t *conn);
bool janus_h2_serve_conn_finished(const janus_h2_serve_conn_t *conn);
void janus_h2_serve_conn_set_drain(janus_h2_serve_conn_t *conn, bool drain);

#endif /* JANUS_HTTP_H2_SERVE_H */
