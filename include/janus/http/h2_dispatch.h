/*
 * h2_dispatch.h - HTTP/2 request dispatch into the router and handlers.
 *
 * The dispatcher owns the per-connection HPACK contexts and per-stream request
 * state. It currently supports respond handlers; reverse_proxy returns 501
 * until the HTTP/2 proxy path is wired.
 */
#ifndef JANUS_HTTP_H2_DISPATCH_H
#define JANUS_HTTP_H2_DISPATCH_H

#include <stdint.h>

#include "janus/core/error.h"
#include "janus/http/h2_conn.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"

typedef struct janus_h2_dispatch janus_h2_dispatch_t;

janus_h2_dispatch_t *janus_h2_dispatch_create(const janus_router_t *router,
                                              janus_h2_connection_t *connection,
                                              const janus_http_limits_t *limits,
                                              uint32_t max_header_list, uint32_t max_frame_size,
                                              janus_error_t *error);
void janus_h2_dispatch_destroy(janus_h2_dispatch_t *dispatch);
int janus_h2_dispatch_frame(void *user, const janus_h2_frame_header_t *header,
                            const unsigned char *payload, janus_buffer_t *output,
                            janus_error_t *error);
int janus_h2_dispatch_flush(janus_h2_dispatch_t *dispatch, janus_buffer_t *output,
                            janus_error_t *error);
void janus_h2_dispatch_reset(void *user, uint32_t stream_id);

#endif /* JANUS_HTTP_H2_DISPATCH_H */
