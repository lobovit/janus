/*
 * connection.h - HTTP/1.x connection state machine.
 *
 * Serves one or more requests on an established connection. The caller owns
 * the socket and is responsible for closing it; this layer owns the request
 * pool, parser, body decoder and response buffers. Protocol errors produce a
 * minimal error response and close the connection.
 */
#ifndef JANUS_HTTP_CONNECTION_H
#define JANUS_HTTP_CONNECTION_H

#include <stddef.h>

#include "janus/config/config.h"
#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"

/**
 * janus_http_connection_serve - Serve requests on an I/O object.
 * @server: server configuration that owns the route table.
 * @router: router built from @server.
 * @io: connected I/O object (owned by caller).
 * @peer: optional numeric peer address for logging.
 * @logger: optional logger.
 * @limits: optional HTTP limits (defaults are used when NULL).
 * @error: optional error context.
 *
 * Return: 0 when the connection was handled and should be closed, negative
 * errno on an internal failure.
 */
int janus_http_connection_serve(const janus_server_config_t *server, const janus_router_t *router,
                                janus_io_t *io, const char *peer, janus_logger_t *logger,
                                const janus_http_limits_t *limits, janus_error_t *error);
int janus_http_connection_serve_prefix(const janus_server_config_t *server,
                                       const janus_router_t *router, janus_io_t *io,
                                       const char *peer, janus_logger_t *logger,
                                       const janus_http_limits_t *limits,
                                       const unsigned char *prefix, size_t prefix_length,
                                       janus_error_t *error);

#endif /* JANUS_HTTP_CONNECTION_H */
