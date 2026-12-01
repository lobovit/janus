#include "janus/http/request.h"

#include <string.h>

void janus_http_request_init(janus_http_request_t *request, janus_pool_t *pool) {
    if (request == NULL) {
        return;
    }

    memset(request, 0, sizeof(*request));
    request->pool = pool;
    request->version = JANUS_HTTP_VERSION_11;
    request->body_mode = JANUS_HTTP_BODY_NONE;
    janus_http_headers_init(&request->headers, pool);
}

void janus_http_request_reset(janus_http_request_t *request) {
    janus_pool_t *pool;

    if (request == NULL) {
        return;
    }

    pool = request->pool;
    janus_http_request_init(request, pool);
}
