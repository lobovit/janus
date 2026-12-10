/*
 * h2_dispatch.h - HTTP/2 request dispatch into the router and handlers.
 *
 * The dispatcher owns the per-connection HPACK contexts and per-stream request
 * state. It supports respond and reverse_proxy handlers and releases completed
 * streams from both the dispatcher and the connection state.
 */
#ifndef JANUS_HTTP_H2_DISPATCH_H
#define JANUS_HTTP_H2_DISPATCH_H

#include <stdbool.h>
#include <stdint.h>

#include "janus/core/error.h"
#include "janus/http/h2_conn.h"
#include "janus/http/limits.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
#include "janus/platform/net.h"

typedef struct janus_h2_dispatch janus_h2_dispatch_t;

janus_h2_dispatch_t *janus_h2_dispatch_create(const janus_router_t *router,
                                              janus_h2_connection_t *connection,
                                              const janus_http_limits_t *limits,
                                              uint32_t max_header_list, uint32_t max_frame_size,
                                              janus_error_t *error);
void janus_h2_dispatch_destroy(janus_h2_dispatch_t *dispatch);
void janus_h2_dispatch_set_transport(janus_h2_dispatch_t *dispatch, janus_io_t *io,
                                     bool strict_sni);
int janus_h2_dispatch_frame(void *user, const janus_h2_frame_header_t *header,
                            const unsigned char *payload, janus_buffer_t *output,
                            janus_error_t *error);
int janus_h2_dispatch_flush(janus_h2_dispatch_t *dispatch, janus_buffer_t *output,
                            janus_error_t *error);
int janus_h2_dispatch_tick(janus_h2_dispatch_t *dispatch, janus_buffer_t *output,
                           janus_error_t *error);
void janus_h2_dispatch_cleanup(janus_h2_dispatch_t *dispatch);
void janus_h2_dispatch_reset(void *user, uint32_t stream_id);

typedef struct janus_h2_dispatch_proxy_event {
    uint32_t stream_id;
    janus_socket_t fd;
    bool want_read;
    bool want_write;
    void *session;
} janus_h2_dispatch_proxy_event_t;

size_t janus_h2_dispatch_proxy_count(const janus_h2_dispatch_t *dispatch);
size_t janus_h2_dispatch_proxy_events(const janus_h2_dispatch_t *dispatch,
                                      janus_h2_dispatch_proxy_event_t *events, size_t capacity);
int janus_h2_dispatch_proxy_step(janus_h2_dispatch_t *dispatch, uint32_t stream_id, bool readable,
                                 bool writable, janus_buffer_t *output, janus_error_t *error);
int janus_h2_dispatch_proxy_session_step(janus_h2_dispatch_t *dispatch, void *session,
                                         bool readable, bool writable, janus_buffer_t *output,
                                         janus_error_t *error);

#endif /* JANUS_HTTP_H2_DISPATCH_H */
