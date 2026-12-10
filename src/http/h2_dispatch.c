#include "janus/http/h2_dispatch.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/http/h2_request.h"
#include "janus/http/h2_response.h"
#include "janus/http/method.h"
#include "janus/http/proxy.h"
#include "janus/http/status.h"
#include "janus/server/metrics.h"
#if defined(JANUS_TLS)
#include "janus/platform/tls.h"
#endif

typedef struct janus_h2_dispatch_stream {
    uint32_t stream_id;
    janus_pool_t *pool;
    janus_buffer_t block;
    janus_buffer_t body;
    janus_h2_response_t response;
    janus_proxy_async_t *async_proxy;
    janus_http_request_t request;
    const janus_handler_config_t *handler;
    bool headers_decoded;
    bool responded;
    bool proxy_pending;
    bool header_end_stream;
    bool trailers_end_stream;
    bool remote_closed;
    bool local_closed;
    bool response_initialized;
    bool async_headers_sent;
    bool async_body_done;
    janus_http_headers_t trailers;
    bool trailers_initialized;
} janus_h2_dispatch_stream_t;

struct janus_h2_dispatch {
    const janus_router_t *router;
    janus_h2_connection_t *connection;
    janus_http_limits_t limits;
    uint32_t max_header_list;
    uint32_t max_frame_size;
    janus_h2_hpack_context_t *decoder;
    janus_h2_hpack_context_t *encoder;
    janus_h2_dispatch_stream_t *streams;
    size_t stream_count;
    size_t stream_capacity;
    janus_io_t *io;
    bool strict_sni;
};

#if defined(JANUS_TLS)
static bool janus_h2_host_matches_sni(const char *host, size_t host_len, const char *sni) {
    size_t sni_len;

    if (sni == NULL || sni[0] == '\0' || host == NULL || host_len == 0) {
        return true;
    }
    sni_len = strlen(sni);
    while (host_len > 0 && host[host_len - 1u] == '.') {
        host_len--;
    }
    while (sni_len > 0 && sni[sni_len - 1u] == '.') {
        sni_len--;
    }
    if (host_len != sni_len) {
        return false;
    }
    for (size_t index = 0; index < host_len; index++) {
        unsigned char left = (unsigned char)host[index];
        unsigned char right = (unsigned char)sni[index];

        if (left >= 'A' && left <= 'Z') {
            left = (unsigned char)(left - 'A' + 'a');
        }
        if (right >= 'A' && right <= 'Z') {
            right = (unsigned char)(right - 'A' + 'a');
        }
        if (left != right) {
            return false;
        }
    }
    return true;
}
#endif

static janus_h2_dispatch_stream_t *janus_h2_dispatch_find(janus_h2_dispatch_t *dispatch,
                                                          uint32_t stream_id) {
    size_t index;

    for (index = 0; index < dispatch->stream_count; index++) {
        if (dispatch->streams[index].stream_id == stream_id) {
            return &dispatch->streams[index];
        }
    }
    return NULL;
}

static void janus_h2_dispatch_remove(janus_h2_dispatch_t *dispatch, size_t index) {
    janus_h2_dispatch_stream_t *stream = &dispatch->streams[index];

    if (stream->async_proxy != NULL) {
        janus_proxy_async_destroy(stream->async_proxy);
    }
    if (stream->response_initialized) {
        janus_h2_response_destroy(&stream->response);
    }
    janus_buffer_free(&stream->block);
    janus_buffer_free(&stream->body);
    janus_pool_destroy(stream->pool);
    dispatch->stream_count--;
    if (index != dispatch->stream_count) {
        dispatch->streams[index] = dispatch->streams[dispatch->stream_count];
    }
}
static int janus_h2_dispatch_add(janus_h2_dispatch_t *dispatch, uint32_t stream_id,
                                 janus_error_t *error) {
    janus_h2_dispatch_stream_t *streams;
    janus_h2_dispatch_stream_t *stream;
    size_t capacity;

    if (dispatch->stream_count == dispatch->stream_capacity) {
        capacity = dispatch->stream_capacity == 0 ? 8u : dispatch->stream_capacity * 2u;
        if (capacity < dispatch->stream_capacity ||
            capacity > SIZE_MAX / sizeof(*dispatch->streams)) {
            JANUS_ERROR_SET(error, -E2BIG, "too many HTTP/2 dispatch streams");
            return -E2BIG;
        }
        streams = (janus_h2_dispatch_stream_t *)realloc(dispatch->streams,
                                                        capacity * sizeof(*dispatch->streams));
        if (streams == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory tracking HTTP/2 dispatch streams");
            return -ENOMEM;
        }
        dispatch->streams = streams;
        dispatch->stream_capacity = capacity;
    }
    stream = &dispatch->streams[dispatch->stream_count];
    memset(stream, 0, sizeof(*stream));
    stream->stream_id = stream_id;
    stream->pool = janus_pool_create(0);
    if (stream->pool == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 request pool");
        return -ENOMEM;
    }
    if (janus_buffer_init(&stream->block, 1024) != 0 ||
        janus_buffer_init(&stream->body, 1024) != 0) {
        janus_buffer_free(&stream->block);
        janus_buffer_free(&stream->body);
        janus_pool_destroy(stream->pool);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 stream buffers");
        return -ENOMEM;
    }
    dispatch->stream_count++;
    return 0;
}

static int janus_h2_dispatch_send_response(janus_h2_dispatch_t *dispatch,
                                           janus_h2_dispatch_stream_t *stream, int status,
                                           const char *body, size_t body_length, bool head_only,
                                           janus_buffer_t *output, janus_error_t *error) {
    janus_h2_response_t response;
    janus_h2_header_field_t fields[3];
    char content_length[32];
    size_t field_count = 1;
    bool end_stream;
    int result;

    fields[0].name = "content-type";
    fields[0].name_len = 12;
    fields[0].value = "text/plain; charset=utf-8";
    fields[0].value_len = 25;
    if (body_length != 0 || head_only) {
        int length = snprintf(content_length, sizeof(content_length), "%zu", body_length);

        if (length < 0) {
            JANUS_ERROR_SET(error, -EIO, "failed to format HTTP/2 Content-Length");
            return -EIO;
        }
        fields[1].name = "content-length";
        fields[1].name_len = 14;
        fields[1].value = content_length;
        fields[1].value_len = (size_t)length;
        field_count = 2;
    }
    if (stream->request.request_id != NULL && field_count < 3u) {
        fields[field_count].name = "x-request-id";
        fields[field_count].name_len = 12;
        fields[field_count].value = stream->request.request_id;
        fields[field_count].value_len = stream->request.request_id_len;
        field_count++;
    }
    end_stream = head_only || body_length == 0;
    result = janus_h2_response_init(&response, dispatch->encoder, output, stream->stream_id,
                                    dispatch->max_frame_size);
    if (result == 0) {
        result = janus_h2_response_send_headers(&response, status, fields, field_count, end_stream,
                                                error);
    }
    if (result == 0 && !end_stream) {
        result = janus_h2_response_write_data(&response, body, body_length, true, error);
    }
    if (result == 0) {
        stream->responded = true;
        janus_metrics_record_request(status);
    }
    janus_h2_response_destroy(&response);
    return result;
}

static janus_h2_stream_t *janus_h2_dispatch_connection_stream(janus_h2_dispatch_t *dispatch,
                                                              uint32_t stream_id) {
    size_t index;

    if (dispatch->connection == NULL) {
        return NULL;
    }
    for (index = 0; index < dispatch->connection->stream_count; index++) {
        if (dispatch->connection->streams[index]->stream_id == stream_id) {
            return dispatch->connection->streams[index];
        }
    }
    return NULL;
}
static int janus_h2_dispatch_store_trailers(janus_h2_dispatch_t *dispatch,
                                            janus_h2_dispatch_stream_t *stream,
                                            const janus_h2_header_field_t *fields, size_t count,
                                            janus_error_t *error) {
    size_t index;

    (void)dispatch;
    if (!stream->trailers_initialized) {
        janus_http_headers_init(&stream->trailers, stream->pool);
        stream->trailers_initialized = true;
    }
    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &fields[index];

        if (field->name_len == 0 || field->name[0] == ':' ||
            janus_http_header_name_equals(field->name, field->name_len, "content-length") ||
            janus_http_header_name_equals(field->name, field->name_len, "transfer-encoding") ||
            janus_http_header_name_equals(field->name, field->name_len, "host") ||
            janus_http_header_name_equals(field->name, field->name_len, "connection") ||
            janus_http_header_name_equals(field->name, field->name_len, "te") ||
            janus_http_header_name_equals(field->name, field->name_len, "trailer") ||
            janus_http_header_name_equals(field->name, field->name_len, "upgrade") ||
            janus_http_header_name_equals(field->name, field->name_len, "proxy-connection") ||
            janus_http_header_name_equals(field->name, field->name_len, "keep-alive")) {
            continue;
        }
        if (janus_http_headers_add(&stream->trailers, field->name, field->name_len, field->value,
                                   field->value_len) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory storing HTTP/2 trailers");
            return -ENOMEM;
        }
    }
    return 0;
}
static int janus_h2_dispatch_proxy(janus_h2_dispatch_t *dispatch,
                                   janus_h2_dispatch_stream_t *stream, janus_buffer_t *output,
                                   janus_error_t *error) {
    const unsigned char *body = janus_buffer_const_data(&stream->body);
    size_t body_length = janus_buffer_length(&stream->body);
    int status = 0;
    bool keep_alive = false;
    bool started = false;
    int result;

    if (stream->request.body_mode != JANUS_HTTP_BODY_NONE &&
        stream->request.content_length != (uint64_t)body_length) {
        stream->proxy_pending = false;
        return janus_h2_dispatch_send_response(dispatch, stream, 400, "content-length mismatch\n",
                                               sizeof("content-length mismatch\n") - 1u,
                                               stream->request.method == JANUS_HTTP_METHOD_HEAD,
                                               output, error);
    }
    if (stream->request.body_mode == JANUS_HTTP_BODY_NONE && body_length != 0) {
        stream->request.body_mode = JANUS_HTTP_BODY_CONTENT_LENGTH;
        stream->request.content_length = (uint64_t)body_length;
    }
    if (!stream->response_initialized) {
        janus_h2_stream_t *connection_stream =
            janus_h2_dispatch_connection_stream(dispatch, stream->stream_id);

        result = janus_h2_response_init(&stream->response, dispatch->encoder, output,
                                        stream->stream_id, dispatch->max_frame_size);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to initialize HTTP/2 proxy response");
            return result;
        }
        if (connection_stream != NULL && dispatch->connection != NULL) {
            janus_h2_response_set_windows(&stream->response, &dispatch->connection->send_window,
                                          &connection_stream->send_window);
        }
        stream->response_initialized = true;
    }
    janus_error_clear(error);
    stream->async_proxy = janus_proxy_async_create(
        &stream->handler->as.reverse_proxy, &stream->request, body_length != 0 ? body : NULL,
        body_length, stream->trailers_initialized ? &stream->trailers : NULL, NULL,
        stream->request.scheme_len == 5 && memcmp(stream->request.scheme, "https", 5) == 0,
        stream->pool, NULL, error);
    if (stream->async_proxy != NULL) {
        return 0;
    }
    janus_error_clear(error);
    result = janus_http_proxy_request_h2(
        &stream->handler->as.reverse_proxy, &stream->request, body_length != 0 ? body : NULL,
        body_length, stream->trailers_initialized ? &stream->trailers : NULL, NULL, NULL,
        &stream->response, &status, &keep_alive, &started, error);
    (void)keep_alive;
    stream->proxy_pending = false;
    if (result == 0) {
        stream->responded = true;
        janus_metrics_record_request(status);
        return 0;
    }
    if (started) {
        stream->responded = true;
        return 0;
    }
    status = result == -ETIMEDOUT
                 ? 504
                 : (result == -ENOTSUP ? 501 : (result == -EHOSTUNREACH ? 503 : 502));
    return janus_h2_dispatch_send_response(dispatch, stream, status, "upstream failure\n", 17,
                                           stream->request.method == JANUS_HTTP_METHOD_HEAD, output,
                                           error);
}
static int janus_h2_dispatch_finish_headers(janus_h2_dispatch_t *dispatch,
                                            janus_h2_dispatch_stream_t *stream, bool end_stream,
                                            janus_buffer_t *output, janus_error_t *error) {
    janus_h2_header_field_t fields[128];
    janus_http_request_t request;
    size_t count = 0;
    size_t consumed = 0;
    size_t route_index = 0;
    int result;

    stream->remote_closed = end_stream;
    {
        size_t block_length = janus_buffer_length(&stream->block);

        result = janus_h2_hpack_decode_context(
            dispatch->decoder, janus_buffer_const_data(&stream->block), block_length, fields,
            sizeof(fields) / sizeof(fields[0]), &count, &consumed, dispatch->max_header_list);
        janus_buffer_clear(&stream->block);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "invalid HTTP/2 header block");
            return result;
        }
        if (consumed != block_length) {
            JANUS_ERROR_SET(error, -EINVAL, "trailing data in HTTP/2 header block");
            return -EINVAL;
        }
    }
    janus_http_request_init(&request, stream->pool);
    result = janus_h2_request_from_headers(fields, count, end_stream, &dispatch->limits, &request,
                                           error);
    if (result != 0) {
        return janus_h2_dispatch_send_response(dispatch, stream, 400, "bad request\n", 12, false,
                                               output, error);
    }
    stream->headers_decoded = true;
#if defined(JANUS_TLS)
    if (dispatch->strict_sni && dispatch->io != NULL && dispatch->io->tls != NULL) {
        const char *sni =
            janus_tls_connection_servername((janus_tls_connection_t *)dispatch->io->tls);

        if (!janus_h2_host_matches_sni(request.host, request.host_len, sni)) {
            return janus_h2_dispatch_send_response(dispatch, stream, 421, "misdirected request\n",
                                                   20, request.method == JANUS_HTTP_METHOD_HEAD,
                                                   output, error);
        }
    }
#endif
    if (dispatch->router == NULL) {
        return janus_h2_dispatch_send_response(dispatch, stream, 500, "internal server error\n", 22,
                                               request.method == JANUS_HTTP_METHOD_HEAD, output,
                                               error);
    }

    result = janus_router_match(dispatch->router, &request, &route_index);
    if (result != 0) {
        return janus_h2_dispatch_send_response(dispatch, stream, 404, "not found\n", 10,
                                               request.method == JANUS_HTTP_METHOD_HEAD, output,
                                               error);
    }
    {
        const janus_route_config_t *route = janus_router_route(dispatch->router, route_index);
        const janus_handler_config_t *handler =
            route != NULL && route->handler_count > 0 ? &route->handlers[0] : NULL;

        if (handler == NULL) {
            return janus_h2_dispatch_send_response(dispatch, stream, 500, "internal server error\n",
                                                   22, request.method == JANUS_HTTP_METHOD_HEAD,
                                                   output, error);
        }
        stream->request = request;
        if (handler->type == JANUS_HANDLER_RESPOND) {
            return janus_h2_dispatch_send_response(
                dispatch, stream, handler->as.respond.status, handler->as.respond.body,
                handler->as.respond.body_len, request.method == JANUS_HTTP_METHOD_HEAD, output,
                error);
        }
        if (handler->type == JANUS_HANDLER_REVERSE_PROXY) {
            stream->request = request;
            stream->handler = handler;
            stream->proxy_pending = true;
            stream->header_end_stream = end_stream;
            if (end_stream) {
                return janus_h2_dispatch_proxy(dispatch, stream, output, error);
            }
            return 0;
        }
        return janus_h2_dispatch_send_response(dispatch, stream, 501, "not implemented\n", 16,
                                               request.method == JANUS_HTTP_METHOD_HEAD, output,
                                               error);
    }
}

static int janus_h2_dispatch_handle_headers(janus_h2_dispatch_t *dispatch,
                                            const janus_h2_frame_header_t *header,
                                            const unsigned char *payload, janus_buffer_t *output,
                                            janus_error_t *error) {
    janus_h2_dispatch_stream_t *stream = janus_h2_dispatch_find(dispatch, header->stream_id);
    size_t offset = 0;
    size_t padding = 0;
    size_t fragment_length;
    int result;

    if (stream == NULL) {
        result = janus_h2_dispatch_add(dispatch, header->stream_id, error);
        if (result != 0) {
            return result;
        }
        stream = &dispatch->streams[dispatch->stream_count - 1u];
    }
    if ((header->flags & JANUS_H2_FLAG_PADDED) != 0) {
        padding = (size_t)payload[0];
        offset = 1;
    }
    if ((header->flags & JANUS_H2_FLAG_PRIORITY) != 0) {
        offset += 5u;
    }
    if (offset > header->length || padding > header->length - offset) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 HEADERS padding");
        return -EINVAL;
    }
    fragment_length = header->length - offset - padding;
    result = janus_buffer_append(&stream->block, payload + offset, fragment_length);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "out of memory buffering HTTP/2 headers");
        return result;
    }
    stream->header_end_stream = (header->flags & JANUS_H2_FLAG_END_STREAM) != 0;
    if ((header->flags & JANUS_H2_FLAG_END_HEADERS) == 0) {
        return 0;
    }
    if (stream->headers_decoded) {
        /* Trailer sections still need HPACK decoding to keep the context valid. */
        janus_h2_header_field_t trailers[16];
        size_t count = 0;
        size_t consumed = 0;

        stream->trailers_end_stream = stream->header_end_stream;
        stream->remote_closed = stream->header_end_stream;
        {
            size_t block_length = janus_buffer_length(&stream->block);

            result = janus_h2_hpack_decode_context(
                dispatch->decoder, janus_buffer_const_data(&stream->block), block_length, trailers,
                sizeof(trailers) / sizeof(trailers[0]), &count, &consumed,
                dispatch->max_header_list);
            janus_buffer_clear(&stream->block);
            if (result == 0 && consumed != block_length) {
                JANUS_ERROR_SET(error, -EINVAL, "trailing data in HTTP/2 trailer block");
                result = -EINVAL;
            }
        }
        if (result == 0) {
            result = janus_h2_dispatch_store_trailers(dispatch, stream, trailers, count, error);
        }
        if (result == 0 && stream->trailers_end_stream && stream->proxy_pending) {
            return janus_h2_dispatch_proxy(dispatch, stream, output, error);
        }
        return result;
    }
    return janus_h2_dispatch_finish_headers(dispatch, stream, stream->header_end_stream, output,
                                            error);
}

static int janus_h2_dispatch_handle_continuation(janus_h2_dispatch_t *dispatch,
                                                 const janus_h2_frame_header_t *header,
                                                 const unsigned char *payload,
                                                 janus_buffer_t *output, janus_error_t *error) {
    janus_h2_dispatch_stream_t *stream = janus_h2_dispatch_find(dispatch, header->stream_id);

    if (stream == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 CONTINUATION without HEADERS");
        return -EINVAL;
    }
    if (janus_buffer_append(&stream->block, payload, header->length) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering HTTP/2 headers");
        return -ENOMEM;
    }
    if ((header->flags & JANUS_H2_FLAG_END_HEADERS) == 0) {
        return 0;
    }
    if (stream->headers_decoded) {
        janus_h2_header_field_t trailers[16];
        size_t count = 0;
        size_t consumed = 0;
        int result;

        stream->trailers_end_stream = stream->header_end_stream;
        stream->remote_closed = stream->header_end_stream;
        {
            size_t block_length = janus_buffer_length(&stream->block);

            result = janus_h2_hpack_decode_context(
                dispatch->decoder, janus_buffer_const_data(&stream->block), block_length, trailers,
                sizeof(trailers) / sizeof(trailers[0]), &count, &consumed,
                dispatch->max_header_list);
            janus_buffer_clear(&stream->block);
            if (result == 0 && consumed != block_length) {
                JANUS_ERROR_SET(error, -EINVAL, "trailing data in HTTP/2 trailer block");
                result = -EINVAL;
            }
        }
        if (result == 0) {
            result = janus_h2_dispatch_store_trailers(dispatch, stream, trailers, count, error);
        }
        if (result == 0 && stream->trailers_end_stream && stream->proxy_pending) {
            return janus_h2_dispatch_proxy(dispatch, stream, output, error);
        }
        return result;
    }
    return janus_h2_dispatch_finish_headers(dispatch, stream, stream->header_end_stream, output,
                                            error);
}

static int janus_h2_dispatch_handle_data(janus_h2_dispatch_t *dispatch,
                                         const janus_h2_frame_header_t *header,
                                         const unsigned char *payload, janus_buffer_t *output,
                                         janus_error_t *error) {
    janus_h2_dispatch_stream_t *stream = janus_h2_dispatch_find(dispatch, header->stream_id);
    size_t offset = 0;
    size_t padding = 0;
    size_t length;
    int result;

    if (stream == NULL) {
        return 0;
    }
    if ((header->flags & JANUS_H2_FLAG_END_STREAM) != 0) {
        stream->remote_closed = true;
    }
    if (!stream->proxy_pending || stream->responded) {
        return 0;
    }
    if ((header->flags & JANUS_H2_FLAG_PADDED) != 0) {
        padding = (size_t)payload[0];
        offset = 1;
    }
    if (offset > header->length || padding > header->length - offset) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 DATA padding");
        return -EINVAL;
    }
    length = header->length - offset - padding;
    if (stream->request.body_mode == JANUS_HTTP_BODY_CONTENT_LENGTH &&
        ((uint64_t)janus_buffer_length(&stream->body) > stream->request.content_length ||
         (uint64_t)length >
             stream->request.content_length - (uint64_t)janus_buffer_length(&stream->body))) {
        stream->proxy_pending = false;
        return janus_h2_dispatch_send_response(dispatch, stream, 400, "content-length mismatch\n",
                                               sizeof("content-length mismatch\n") - 1u,
                                               stream->request.method == JANUS_HTTP_METHOD_HEAD,
                                               output, error);
    }
    if (dispatch->limits.max_body_bytes != JANUS_HTTP_LIMIT_UNLIMITED &&
        (janus_buffer_length(&stream->body) > dispatch->limits.max_body_bytes ||
         length > dispatch->limits.max_body_bytes - janus_buffer_length(&stream->body))) {
        stream->proxy_pending = false;
        return janus_h2_dispatch_send_response(dispatch, stream, 413, "payload too large\n", 18,
                                               stream->request.method == JANUS_HTTP_METHOD_HEAD,
                                               output, error);
    }
    result = janus_buffer_append(&stream->body, payload + offset, length);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "out of memory buffering HTTP/2 request body");
        return result;
    }
    if ((header->flags & JANUS_H2_FLAG_END_STREAM) != 0) {
        stream->remote_closed = true;
        return janus_h2_dispatch_proxy(dispatch, stream, output, error);
    }
    return 0;
}
int janus_h2_dispatch_frame(void *user, const janus_h2_frame_header_t *header,
                            const unsigned char *payload, janus_buffer_t *output,
                            janus_error_t *error) {
    janus_h2_dispatch_t *dispatch = (janus_h2_dispatch_t *)user;

    if (dispatch == NULL || header == NULL || output == NULL ||
        (header->length != 0 && payload == NULL)) {
        return -EINVAL;
    }
    switch (header->type) {
        case JANUS_H2_FRAME_HEADERS:
            return janus_h2_dispatch_handle_headers(dispatch, header, payload, output, error);
        case JANUS_H2_FRAME_CONTINUATION:
            return janus_h2_dispatch_handle_continuation(dispatch, header, payload, output, error);
        case JANUS_H2_FRAME_DATA:
            return janus_h2_dispatch_handle_data(dispatch, header, payload, output, error);
        default:
            return 0;
    }
}

int janus_h2_dispatch_flush(janus_h2_dispatch_t *dispatch, janus_buffer_t *output,
                            janus_error_t *error) {
    size_t index;

    if (dispatch == NULL) {
        return -EINVAL;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        janus_h2_dispatch_stream_t *stream = &dispatch->streams[index];
        int result;

        if (!stream->response_initialized || stream->response.ended) {
            continue;
        }
        stream->response.output = output;
        result = janus_h2_response_flush(&stream->response, error);
        if (result != 0) {
            return result;
        }
        if (stream->async_proxy != NULL && stream->async_headers_sent && !stream->async_body_done &&
            !stream->response.ended) {
            result = janus_h2_dispatch_proxy_step(dispatch, stream->stream_id, false, false, output,
                                                  error);
            if (result != 0) {
                return result;
            }
        }
        if (stream->async_proxy != NULL && stream->async_body_done && !stream->response.ended) {
            result = janus_proxy_async_end_h2(stream->async_proxy, &stream->response, error);
            if (result == 0) {
                janus_proxy_async_destroy(stream->async_proxy);
                stream->async_proxy = NULL;
                stream->proxy_pending = false;
                stream->responded = true;
            } else if (result != -EAGAIN) {
                return result;
            }
        }
    }
    janus_h2_dispatch_cleanup(dispatch);
    return 0;
}

int janus_h2_dispatch_tick(janus_h2_dispatch_t *dispatch, janus_buffer_t *output,
                           janus_error_t *error) {
    size_t index;

    if (dispatch == NULL || output == NULL) {
        return -EINVAL;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        janus_h2_dispatch_stream_t *stream = &dispatch->streams[index];
        int result;

        if (stream->async_proxy == NULL ||
            janus_net_is_valid(janus_proxy_async_fd(stream->async_proxy))) {
            continue;
        }
        result =
            janus_h2_dispatch_proxy_step(dispatch, stream->stream_id, false, false, output, error);
        if (result != 0) {
            return result;
        }
    }
    janus_h2_dispatch_cleanup(dispatch);
    return 0;
}

static bool janus_h2_dispatch_local_done(const janus_h2_dispatch_stream_t *stream) {
    if (stream->response_initialized) {
        return stream->response.ended && stream->async_proxy == NULL;
    }
    return stream->responded;
}

void janus_h2_dispatch_cleanup(janus_h2_dispatch_t *dispatch) {
    size_t index = 0;

    if (dispatch == NULL) {
        return;
    }
    while (index < dispatch->stream_count) {
        janus_h2_dispatch_stream_t *stream = &dispatch->streams[index];

        if (!stream->local_closed && janus_h2_dispatch_local_done(stream)) {
            bool closed = false;

            if (dispatch->connection == NULL) {
                stream->local_closed = true;
            } else if (janus_h2_connection_stream_close_local(dispatch->connection,
                                                              stream->stream_id, &closed) == 0) {
                stream->local_closed = true;
                if (closed) {
                    stream->remote_closed = true;
                }
            }
        }
        if (stream->local_closed && stream->remote_closed) {
            janus_h2_dispatch_remove(dispatch, index);
            continue;
        }
        index++;
    }
}

void janus_h2_dispatch_reset(void *user, uint32_t stream_id) {
    janus_h2_dispatch_t *dispatch = (janus_h2_dispatch_t *)user;
    size_t index;

    if (dispatch == NULL) {
        return;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        if (dispatch->streams[index].stream_id == stream_id) {
            janus_h2_dispatch_remove(dispatch, index);
            return;
        }
    }
}
size_t janus_h2_dispatch_proxy_count(const janus_h2_dispatch_t *dispatch) {
    size_t index;
    size_t count = 0;

    if (dispatch == NULL) {
        return 0;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        if (dispatch->streams[index].async_proxy != NULL) {
            count++;
        }
    }
    return count;
}

size_t janus_h2_dispatch_proxy_events(const janus_h2_dispatch_t *dispatch,
                                      janus_h2_dispatch_proxy_event_t *events, size_t capacity) {
    size_t index;
    size_t count = 0;

    if (dispatch == NULL || events == NULL) {
        return 0;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        const janus_h2_dispatch_stream_t *stream = &dispatch->streams[index];
        void *session;
        janus_socket_t fd;
        size_t emitted;
        bool duplicate = false;

        if (stream->async_proxy == NULL) {
            continue;
        }
        session = janus_proxy_async_h2_session(stream->async_proxy);
        if (session != NULL) {
            for (emitted = 0; emitted < count; emitted++) {
                if (events[emitted].session == session) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) {
                continue;
            }
        }
        fd = janus_proxy_async_fd(stream->async_proxy);
        if (!janus_net_is_valid(fd)) {
            continue;
        }
        if (count >= capacity) {
            break;
        }
        events[count].stream_id = stream->stream_id;
        events[count].fd = fd;
        events[count].want_read = janus_proxy_async_want_read(stream->async_proxy);
        events[count].want_write = janus_proxy_async_want_write(stream->async_proxy);
        events[count].session = session;
        count++;
    }
    return count;
}

int janus_h2_dispatch_proxy_step(janus_h2_dispatch_t *dispatch, uint32_t stream_id, bool readable,
                                 bool writable, janus_buffer_t *output, janus_error_t *error) {
    janus_h2_dispatch_stream_t *stream;
    int result;

    if (dispatch == NULL || output == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid async dispatch step arguments");
        return -EINVAL;
    }
    stream = janus_h2_dispatch_find(dispatch, stream_id);
    if (stream == NULL || stream->async_proxy == NULL) {
        return 0;
    }
    result = janus_proxy_async_step(stream->async_proxy, readable, writable, error);
    if (result != 0) {
        if (!stream->async_headers_sent) {
            int status = result == -ETIMEDOUT
                             ? 504
                             : (result == -ENOTSUP ? 501 : (result == -EHOSTUNREACH ? 503 : 502));

            janus_proxy_async_destroy(stream->async_proxy);
            stream->async_proxy = NULL;
            stream->proxy_pending = false;
            return janus_h2_dispatch_send_response(
                dispatch, stream, status, "upstream failure\n", 17,
                stream->request.method == JANUS_HTTP_METHOD_HEAD, output, error);
        }
        janus_proxy_async_destroy(stream->async_proxy);
        stream->async_proxy = NULL;
        stream->proxy_pending = false;
        stream->responded = true;
        return 0;
    }

    if (!stream->async_headers_sent && janus_proxy_async_headers_ready(stream->async_proxy)) {
        bool started = false;

        result = janus_proxy_async_send_h2_headers(stream->async_proxy, &stream->response,
                                                   stream->request.method == JANUS_HTTP_METHOD_HEAD,
                                                   &started, error);
        if (result != 0) {
            janus_proxy_async_destroy(stream->async_proxy);
            stream->async_proxy = NULL;
            stream->proxy_pending = false;
            if (!started) {
                return janus_h2_dispatch_send_response(
                    dispatch, stream, 502, "upstream failure\n", 17,
                    stream->request.method == JANUS_HTTP_METHOD_HEAD, output, error);
            }
            stream->responded = true;
            return 0;
        }
        stream->async_headers_sent = true;
        stream->responded = true;
        {
            janus_proxy_async_response_t proxy_response;

            janus_metrics_record_request(
                janus_proxy_async_response(stream->async_proxy, &proxy_response)
                    ? proxy_response.status
                    : 200);
        }
    }

    for (;;) {
        unsigned char chunk[8192];
        size_t produced = 0;
        bool done = false;

        result = janus_proxy_async_read_body(stream->async_proxy, chunk, sizeof(chunk), &produced,
                                             &done, error);
        if (result != 0) {
            janus_proxy_async_destroy(stream->async_proxy);
            stream->async_proxy = NULL;
            stream->proxy_pending = false;
            stream->responded = true;
            return 0;
        }
        if (produced != 0 && !stream->response.ended) {
            result = janus_h2_response_write_data(&stream->response, chunk, produced, false, error);
            if (result != 0) {
                janus_proxy_async_destroy(stream->async_proxy);
                stream->async_proxy = NULL;
                stream->proxy_pending = false;
                stream->responded = true;
                return result;
            }
        }
        if (done) {
            stream->async_body_done = true;
            if (!stream->response.ended) {
                result = janus_proxy_async_end_h2(stream->async_proxy, &stream->response, error);
            }
            if (result == -EAGAIN && !stream->response.ended) {
                return 0;
            }
            janus_proxy_async_destroy(stream->async_proxy);
            stream->async_proxy = NULL;
            stream->proxy_pending = false;
            stream->responded = true;
            return result;
        }
        if (produced == 0) {
            break;
        }
    }
    return 0;
}
int janus_h2_dispatch_proxy_session_step(janus_h2_dispatch_t *dispatch, void *session,
                                         bool readable, bool writable, janus_buffer_t *output,
                                         janus_error_t *error) {
    size_t index;

    if (dispatch == NULL || session == NULL || output == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 session step arguments");
        return -EINVAL;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        janus_h2_dispatch_stream_t *stream = &dispatch->streams[index];

        if (stream->async_proxy == NULL ||
            janus_proxy_async_h2_session(stream->async_proxy) != session) {
            continue;
        }
        {
            int result = janus_h2_dispatch_proxy_step(dispatch, stream->stream_id, readable,
                                                      writable, output, error);

            if (result != 0) {
                return result;
            }
        }
    }
    return 0;
}

janus_h2_dispatch_t *janus_h2_dispatch_create(const janus_router_t *router,
                                              janus_h2_connection_t *connection,
                                              const janus_http_limits_t *limits,
                                              uint32_t max_header_list, uint32_t max_frame_size,
                                              janus_error_t *error) {
    janus_h2_dispatch_t *dispatch;

    dispatch = (janus_h2_dispatch_t *)calloc(1, sizeof(*dispatch));
    if (dispatch == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 dispatcher");
        return NULL;
    }
    dispatch->router = router;
    dispatch->connection = connection;
    if (limits == NULL) {
        janus_http_limits_defaults(&dispatch->limits);
    } else {
        dispatch->limits = *limits;
    }
    dispatch->max_header_list = max_header_list != 0 ? max_header_list : 65536u;
    dispatch->max_frame_size = max_frame_size != 0 ? max_frame_size : 16384u;
    if (janus_h2_hpack_context_init(&dispatch->decoder, 4096) != 0 ||
        janus_h2_hpack_context_init(&dispatch->encoder, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 HPACK contexts");
        janus_h2_dispatch_destroy(dispatch);
        return NULL;
    }
    return dispatch;
}

void janus_h2_dispatch_set_transport(janus_h2_dispatch_t *dispatch, janus_io_t *io,
                                     bool strict_sni) {
    if (dispatch == NULL) {
        return;
    }
    dispatch->io = io;
    dispatch->strict_sni = strict_sni && io != NULL && io->tls != NULL;
}

void janus_h2_dispatch_destroy(janus_h2_dispatch_t *dispatch) {
    size_t index;

    if (dispatch == NULL) {
        return;
    }
    for (index = 0; index < dispatch->stream_count; index++) {
        if (dispatch->streams[index].async_proxy != NULL) {
            janus_proxy_async_destroy(dispatch->streams[index].async_proxy);
        }
        if (dispatch->streams[index].response_initialized) {
            janus_h2_response_destroy(&dispatch->streams[index].response);
        }
        janus_buffer_free(&dispatch->streams[index].block);
        janus_buffer_free(&dispatch->streams[index].body);
        janus_pool_destroy(dispatch->streams[index].pool);
    }
    free(dispatch->streams);
    janus_h2_hpack_context_destroy(dispatch->decoder);
    janus_h2_hpack_context_destroy(dispatch->encoder);
    free(dispatch);
}
