/*
 * router.h - First-match router over configured routes.
 *
 * Routes are evaluated in configuration order. A route matches when any of its
 * matcher sets matches; within a set every configured matcher must match.
 * Hosts are case-insensitive and support a leading "*." wildcard or "*"; paths
 * are case-sensitive and support a trailing "*" wildcard; methods are exact.
 */
#ifndef JANUS_HTTP_ROUTER_H
#define JANUS_HTTP_ROUTER_H

#include <stddef.h>

#include "janus/config/config.h"
#include "janus/core/error.h"
#include "janus/core/mem_pool.h"
#include "janus/http/request.h"

typedef struct janus_router janus_router_t;

janus_router_t *janus_router_create(janus_pool_t *pool, const janus_server_config_t *server,
                                    janus_error_t *error);

void janus_router_destroy(janus_router_t *router);

/**
 * janus_router_match - Find the first matching route.
 * @router: router.
 * @request: parsed request.
 * @route_index: receives the matching route index.
 *
 * Return: 0 on match, -ENOENT when no route matches, -EINVAL on bad arguments.
 */
int janus_router_match(const janus_router_t *router, const janus_http_request_t *request,
                       size_t *route_index);

const janus_route_config_t *janus_router_route(const janus_router_t *router, size_t route_index);

#endif /* JANUS_HTTP_ROUTER_H */
