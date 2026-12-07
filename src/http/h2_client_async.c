#include "janus/http/h2_client_async.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/h2.h"
#include "janus/http/h2_response.h"
#include "janus/http/method.h"
#include "janus/platform/io.h"
#include "janus/platform/net.h"
#include "janus/server/metrics.h"
#if defined(JANUS_TLS)
#include "janus/platform/tls.h"
#endif

#define JANUS_H2_ASYNC_MAX_WINDOW 0x7fffffffu
#define JANUS_H2_ASYNC_INITIAL_STREAM_WINDOW 65535
#define JANUS_H2_ASYNC_CONNECTION_WINDOW (1024u * 1024u)
#define JANUS_H2_ASYNC_MAX_FRAME 16384u
#define JANUS_H2_ASYNC_MAX_CONCURRENT 100u
#define JANUS_H2_ASYNC_MAX_HEADER_LIST 65536u
#define JANUS_H2_ASYNC_MAX_CONTINUATIONS 16u
#define JANUS_H2_ASYNC_MAX_HEADER_BLOCK (256u * 1024u)

typedef enum janus_h2_async_state {
    JANUS_H2_ASYNC_CONNECTING = 0,
    JANUS_H2_ASYNC_TLS_HANDSHAKE,
    JANUS_H2_ASYNC_OPEN,
    JANUS_H2_ASYNC_DRAINING,
    JANUS_H2_ASYNC_CLOSED,
} janus_h2_async_state_t;

struct janus_h2_async_stream {
    janus_h2_async_session_t *session;
    janus_pool_t *pool;
    uint32_t stream_id;
    const unsigned char *body;
    size_t body_length;
    size_t body_offset;
    const janus_http_headers_t *request_trailers;
    janus_h2_header_field_t *request_fields;
    size_t request_field_count;
    bool headers_sent;
    bool request_done;
    int64_t send_window;
    int64_t recv_window;
    int status;
    unsigned int interim_responses;
    janus_http_headers_t headers;
    janus_http_headers_t trailers;
    bool headers_initialized;
    bool trailers_initialized;
    bool headers_done;
    bool trailers_done;
    bool body_done;
    bool bodyless;
    bool head_request;
    bool failed;
    bool retryable;
    bool end_stream_received;
    janus_buffer_t body_pending;
    bool body_pending_initialized;
};

struct janus_h2_async_session {
    janus_h2_async_context_t *context;
    const janus_upstream_config_t *upstream;
    janus_h2_async_session_t *next;
    janus_socket_t fd;
    janus_io_t io;
    bool tls_active;
    bool tls_handshake_done;
    bool tls_want_write;
    janus_h2_async_state_t state;
    bool preface_sent;
    bool settings_acked;
    bool goaway;
    uint32_t goaway_last_stream_id;
    janus_h2_hpack_context_t *encoder;
    janus_h2_hpack_context_t *decoder;
    janus_h2_settings_t peer_settings;
    janus_buffer_t outgoing;
    janus_buffer_t incoming;
    janus_buffer_t header_block;
    bool outgoing_initialized;
    bool incoming_initialized;
    bool header_block_initialized;
    uint32_t next_stream_id;
    uint32_t continuation_stream_id;
    uint32_t continuation_count;
    size_t continuation_bytes;
    bool continuation_active;
    bool continuation_end_stream;
    int64_t connection_send_window;
    int64_t connection_recv_window;
    janus_h2_async_stream_t **streams;
    size_t stream_count;
    size_t stream_capacity;
    uint64_t generation;
    uint64_t last_used_ns;
    bool failed;
    bool discard;
    int error_code;
};

struct janus_h2_async_context {
    janus_h2_async_session_t *sessions;
    struct janus_h2_async_context *next;
};

static janus_h2_async_context_t *janus_h2_async_registry;
static atomic_flag janus_h2_async_registry_lock = ATOMIC_FLAG_INIT;
static _Thread_local janus_h2_async_context_t *janus_h2_async_thread_context;

static void janus_h2_async_registry_acquire(void) {
    while (atomic_flag_test_and_set_explicit(&janus_h2_async_registry_lock, memory_order_acquire)) {
    }
}

static void janus_h2_async_registry_release(void) {
    atomic_flag_clear_explicit(&janus_h2_async_registry_lock, memory_order_release);
}

static int janus_h2_async_append_frame(janus_buffer_t *output, uint8_t type, uint8_t flags,
                                       uint32_t stream_id, const unsigned char *payload,
                                       size_t length) {
    janus_h2_frame_header_t header;
    unsigned char encoded[9];
    int result;

    if (length > 0xffffffu) {
        return -E2BIG;
    }
    header.length = (uint32_t)length;
    header.type = type;
    header.flags = flags;
    header.stream_id = stream_id;
    result = janus_h2_frame_header_encode(&header, encoded);
    if (result != 0) {
        return result;
    }
    result = janus_buffer_append(output, encoded, sizeof(encoded));
    if (result == 0 && length != 0) {
        result = janus_buffer_append(output, payload, length);
    }
    return result;
}

static char *janus_h2_async_copy_lower(janus_pool_t *pool, const char *data, size_t length) {
    char *copy = (char *)janus_pool_alloc(pool, length + 1u);
    size_t index;

    if (copy == NULL) {
        return NULL;
    }
    for (index = 0; index < length; index++) {
        unsigned char ch = (unsigned char)data[index];

        copy[index] = (char)(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
    }
    copy[length] = '\0';
    return copy;
}

static bool janus_h2_async_skip_header(const char *name, size_t length) {
    static const char *const skipped[] = {
        "connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade",
        "host",       "te",         "trailer",          "content-length",
    };
    size_t index;

    for (index = 0; index < sizeof(skipped) / sizeof(skipped[0]); index++) {
        if (length == strlen(skipped[index]) && memcmp(name, skipped[index], length) == 0) {
            return true;
        }
    }
    return false;
}

static bool janus_h2_async_build_path(const janus_http_request_t *request, janus_pool_t *pool,
                                      char **path_out, size_t *path_len_out) {
    size_t path_len = request->path_len != 0 ? request->path_len : 1u;
    size_t total = path_len + (request->query_len != 0 ? request->query_len + 1u : 0u);
    char *path = (char *)janus_pool_alloc(pool, total);

    if (path == NULL) {
        return false;
    }
    if (request->path_len != 0) {
        memcpy(path, request->path, request->path_len);
    } else {
        path[0] = '/';
    }
    if (request->query_len != 0) {
        path[path_len] = '?';
        memcpy(path + path_len + 1u, request->query, request->query_len);
    }
    *path_out = path;
    *path_len_out = total;
    return true;
}

static janus_h2_async_stream_t *janus_h2_async_find_stream(janus_h2_async_session_t *session,
                                                           uint32_t stream_id) {
    size_t index;

    for (index = 0; index < session->stream_count; index++) {
        if (session->streams[index]->stream_id == stream_id) {
            return session->streams[index];
        }
    }
    return NULL;
}

static void janus_h2_async_remove_stream(janus_h2_async_session_t *session,
                                         janus_h2_async_stream_t *stream) {
    size_t index;

    for (index = 0; index < session->stream_count; index++) {
        if (session->streams[index] == stream) {
            session->stream_count--;
            if (index != session->stream_count) {
                session->streams[index] = session->streams[session->stream_count];
            }
            return;
        }
    }
}

static void janus_h2_async_session_unlink(janus_h2_async_session_t *session) {
    janus_h2_async_session_t **link = &session->context->sessions;

    while (*link != NULL) {
        if (*link == session) {
            *link = session->next;
            return;
        }
        link = &(*link)->next;
    }
}

static void janus_h2_async_session_destroy(janus_h2_async_session_t *session) {
    if (session == NULL) {
        return;
    }
    janus_h2_async_session_unlink(session);
#if defined(JANUS_TLS)
    if (session->io.tls != NULL) {
        janus_io_tls_destroy(&session->io);
    }
#else
    (void)session->tls_active;
#endif
    if (janus_net_is_valid(session->fd)) {
        janus_net_close(session->fd);
    }
    if (session->header_block_initialized) {
        janus_buffer_free(&session->header_block);
    }
    if (session->incoming_initialized) {
        janus_buffer_free(&session->incoming);
    }
    if (session->outgoing_initialized) {
        janus_buffer_free(&session->outgoing);
    }
    janus_h2_hpack_context_destroy(session->decoder);
    janus_h2_hpack_context_destroy(session->encoder);
    free((void *)session->streams);
    free(session);
}

static janus_h2_async_session_t *
janus_h2_async_session_create(janus_h2_async_context_t *context,
                              const janus_upstream_config_t *upstream, janus_socket_t fd, void *tls,
                              bool tls_active, janus_error_t *error) {
    janus_h2_async_session_t *session;

    session = (janus_h2_async_session_t *)calloc(1, sizeof(*session));
    if (session == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 async session");
#if defined(JANUS_TLS)
        if (tls != NULL) {
            janus_tls_connection_destroy((janus_tls_connection_t *)tls);
        }
#else
        (void)tls;
#endif
        if (janus_net_is_valid(fd)) {
            janus_net_close(fd);
        }
        return NULL;
    }
    session->context = context;
    session->upstream = upstream;
    session->fd = fd;
    session->state = tls_active ? JANUS_H2_ASYNC_TLS_HANDSHAKE : JANUS_H2_ASYNC_CONNECTING;
    session->next_stream_id = 1;
    session->connection_send_window = JANUS_H2_ASYNC_INITIAL_STREAM_WINDOW;
    session->connection_recv_window = JANUS_H2_ASYNC_INITIAL_STREAM_WINDOW;
    janus_io_init(&session->io, fd);
    if (tls != NULL) {
        janus_io_set_tls(&session->io, tls);
        session->tls_active = true;
    }
    janus_h2_settings_defaults(&session->peer_settings);
    if (janus_buffer_init(&session->outgoing, 512) != 0 ||
        janus_buffer_init(&session->incoming, 1024) != 0 ||
        janus_buffer_init(&session->header_block, 1024) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory allocating HTTP/2 async buffers");
        janus_h2_async_session_destroy(session);
        return NULL;
    }
    session->outgoing_initialized = true;
    session->incoming_initialized = true;
    session->header_block_initialized = true;
    if (janus_h2_hpack_context_init(&session->encoder, 4096) != 0 ||
        janus_h2_hpack_context_init(&session->decoder, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 async HPACK");
        janus_h2_async_session_destroy(session);
        return NULL;
    }
    session->last_used_ns = janus_monotonic_ns();
    session->next = context->sessions;
    context->sessions = session;
    return session;
}

janus_h2_async_context_t *janus_h2_async_context_get(void) {
    janus_h2_async_context_t *context = janus_h2_async_thread_context;

    if (context != NULL) {
        return context;
    }
    context = (janus_h2_async_context_t *)calloc(1, sizeof(*context));
    if (context == NULL) {
        return NULL;
    }
    janus_h2_async_registry_acquire();
    context->next = janus_h2_async_registry;
    janus_h2_async_registry = context;
    janus_h2_async_registry_release();
    janus_h2_async_thread_context = context;
    return context;
}

static uint32_t janus_h2_async_effective_max_concurrent(const janus_h2_async_session_t *session) {
    if (session->peer_settings.has_max_concurrent_streams &&
        session->peer_settings.max_concurrent_streams != 0) {
        return session->peer_settings.max_concurrent_streams;
    }
    return JANUS_H2_ASYNC_MAX_CONCURRENT;
}

static bool janus_h2_async_session_usable(janus_h2_async_session_t *session,
                                          const janus_upstream_config_t *upstream) {
    if (session->upstream != upstream || session->failed || session->goaway || session->discard) {
        return false;
    }
    if (session->state != JANUS_H2_ASYNC_OPEN && session->state != JANUS_H2_ASYNC_CONNECTING) {
        return false;
    }
    if (session->stream_count >= (size_t)janus_h2_async_effective_max_concurrent(session)) {
        return false;
    }
    if (!janus_net_is_valid(session->fd)) {
        return false;
    }
    if (session->stream_count == 0 && !janus_net_idle_connection_usable(session->fd)) {
        return false;
    }
    return true;
}

janus_h2_async_session_t *janus_h2_async_session_acquire(janus_h2_async_context_t *context,
                                                         const janus_upstream_config_t *upstream) {
    janus_h2_async_session_t *session;
    uint64_t now;

    if (context == NULL || upstream == NULL) {
        return NULL;
    }
    now = janus_monotonic_ns();
    session = context->sessions;
    while (session != NULL) {
        janus_h2_async_session_t *next = session->next;

        if (janus_h2_async_session_usable(session, upstream)) {
            session->last_used_ns = now;
            return session;
        }
        session = next;
    }
    return NULL;
}

static const char *janus_h2_async_connect_host(const janus_upstream_config_t *upstream,
                                               char *buffer, size_t capacity,
                                               janus_error_t *error) {
    if (upstream->host_len >= 2u && upstream->host[0] == '[' &&
        upstream->host[upstream->host_len - 1u] == ']') {
        if (upstream->host_len - 1u > capacity) {
            JANUS_ERROR_SET(error, -EINVAL, "upstream host name too long");
            return NULL;
        }
        memcpy(buffer, upstream->host + 1, upstream->host_len - 2u);
        buffer[upstream->host_len - 2u] = '\0';
        return buffer;
    }
    return upstream->host;
}

janus_h2_async_session_t *janus_h2_async_session_connect(janus_h2_async_context_t *context,
                                                         const janus_upstream_config_t *upstream,
                                                         janus_error_t *error) {
    char connect_host[256];
    const char *host;
    janus_socket_t fd = JANUS_INVALID_SOCKET;

    if (context == NULL || upstream == NULL || upstream->tls) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 async connect request");
        return NULL;
    }
    host = janus_h2_async_connect_host(upstream, connect_host, sizeof(connect_host), error);
    if (host == NULL) {
        return NULL;
    }
    {
        int result = janus_net_connect(host, upstream->port, true, &fd, error);

        if (result != 0 && result != -EINPROGRESS) {
            if (janus_net_is_valid(fd)) {
                janus_net_close(fd);
            }
            return NULL;
        }
    }
    if (janus_net_set_nonblocking(fd, true) != 0 || janus_net_set_nodelay(fd, true) != 0) {
        janus_net_close(fd);
        JANUS_ERROR_SET(error, -EIO, "failed to configure HTTP/2 async connection");
        return NULL;
    }
    return janus_h2_async_session_create(context, upstream, fd, NULL, false, error);
}

janus_h2_async_session_t *janus_h2_async_session_adopt(janus_h2_async_context_t *context,
                                                       const janus_upstream_config_t *upstream,
                                                       janus_socket_t fd, void *tls,
                                                       janus_error_t *error) {
    janus_h2_async_session_t *session;

    if (context == NULL || upstream == NULL || !janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 async adopt request");
        return NULL;
    }
    session = janus_h2_async_session_create(context, upstream, fd, tls, tls != NULL, error);
    if (session == NULL) {
        return NULL;
    }
    session->state = JANUS_H2_ASYNC_OPEN;
    session->tls_handshake_done = tls != NULL;
    return session;
}

static int janus_h2_async_session_send_settings(janus_buffer_t *output, janus_error_t *error) {
    janus_h2_settings_t settings;
    janus_buffer_t payload;
    int result;

    janus_h2_settings_defaults(&settings);
    settings.has_header_table_size = true;
    settings.header_table_size = 4096;
    settings.has_enable_push = true;
    settings.enable_push = false;
    settings.has_max_concurrent_streams = true;
    settings.max_concurrent_streams = JANUS_H2_ASYNC_MAX_CONCURRENT;
    settings.has_max_header_list_size = true;
    settings.max_header_list_size = JANUS_H2_ASYNC_MAX_HEADER_LIST;
    if (janus_buffer_init(&payload, 64) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 SETTINGS");
        return -ENOMEM;
    }
    result = janus_h2_settings_encode(&settings, &payload);
    if (result == 0) {
        result = janus_h2_async_append_frame(output, JANUS_H2_FRAME_SETTINGS, 0, 0,
                                             janus_buffer_const_data(&payload),
                                             janus_buffer_length(&payload));
    }
    janus_buffer_free(&payload);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to encode HTTP/2 async SETTINGS");
    }
    return result;
}

static int janus_h2_async_session_write_preface(janus_h2_async_session_t *session,
                                                janus_error_t *error) {
    int result;

    if (session->preface_sent) {
        return 0;
    }
    result = janus_buffer_append(&session->outgoing, JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN);
    if (result == 0) {
        result = janus_h2_async_session_send_settings(&session->outgoing, error);
    }
    if (result == 0) {
        result = janus_h2_window_update_encode(&session->outgoing, 0,
                                               JANUS_H2_ASYNC_CONNECTION_WINDOW -
                                                   JANUS_H2_ASYNC_INITIAL_STREAM_WINDOW);
    }
    if (result != 0) {
        return result;
    }
    session->connection_recv_window = (int64_t)JANUS_H2_ASYNC_CONNECTION_WINDOW;
    session->preface_sent = true;
    session->state = JANUS_H2_ASYNC_OPEN;
    return 0;
}

static int janus_h2_async_send_header_block(janus_h2_async_session_t *session,
                                            const unsigned char *block, size_t length,
                                            uint32_t stream_id, bool end_stream,
                                            janus_error_t *error) {
    size_t offset = 0;
    int result;

    if (length == 0) {
        return janus_h2_async_append_frame(
            &session->outgoing, JANUS_H2_FRAME_HEADERS,
            (uint8_t)(JANUS_H2_FLAG_END_HEADERS | (end_stream ? JANUS_H2_FLAG_END_STREAM : 0)),
            stream_id, NULL, 0);
    }
    while (offset < length) {
        size_t chunk = length - offset;
        bool first = offset == 0;
        uint8_t flags = 0;

        if (chunk > JANUS_H2_ASYNC_MAX_FRAME) {
            chunk = JANUS_H2_ASYNC_MAX_FRAME;
        }
        if (first && end_stream) {
            flags |= JANUS_H2_FLAG_END_STREAM;
        }
        if (offset + chunk == length) {
            flags |= JANUS_H2_FLAG_END_HEADERS;
        }
        result = janus_h2_async_append_frame(
            &session->outgoing, first ? JANUS_H2_FRAME_HEADERS : JANUS_H2_FRAME_CONTINUATION, flags,
            stream_id, block + offset, chunk);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to encode HTTP/2 async headers");
            return result;
        }
        offset += chunk;
    }
    return 0;
}

static int janus_h2_async_send_request_headers(janus_h2_async_session_t *session,
                                               janus_h2_async_stream_t *stream,
                                               janus_error_t *error) {
    janus_buffer_t block;
    bool end_stream = stream->body_length == 0 &&
                      (stream->request_trailers == NULL || stream->request_trailers->count == 0);
    int result;

    if (janus_buffer_init(&block, 256) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 async request");
        return -ENOMEM;
    }
    result = janus_h2_hpack_encode_context(session->encoder, stream->request_fields,
                                           stream->request_field_count, &block);
    if (result == 0) {
        result = janus_h2_async_send_header_block(session, janus_buffer_const_data(&block),
                                                  janus_buffer_length(&block), stream->stream_id,
                                                  end_stream, error);
    }
    janus_buffer_free(&block);
    if (result != 0) {
        return result;
    }
    free(stream->request_fields);
    stream->request_fields = NULL;
    stream->request_field_count = 0;
    stream->headers_sent = true;
    if (end_stream) {
        stream->request_done = true;
    }
    return 0;
}

static int janus_h2_async_send_request_trailers(janus_h2_async_session_t *session,
                                                janus_h2_async_stream_t *stream,
                                                janus_error_t *error) {
    janus_buffer_t block;
    janus_h2_header_field_t *fields;
    size_t count = 0;
    size_t index = 0;
    const janus_http_header_t *header;
    int result;

    if (stream->request_trailers == NULL || stream->request_trailers->count == 0) {
        stream->request_done = true;
        return 0;
    }
    for (header = stream->request_trailers->head; header != NULL; header = header->next) {
        if (!janus_h2_async_skip_header(header->name, header->name_len) && header->name[0] != ':') {
            count++;
        }
    }
    fields = (janus_h2_header_field_t *)calloc(count != 0 ? count : 1u, sizeof(*fields));
    if (fields == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 async trailers");
        return -ENOMEM;
    }
    for (header = stream->request_trailers->head; header != NULL && index < count;
         header = header->next) {
        char *name;

        if (janus_h2_async_skip_header(header->name, header->name_len) || header->name[0] == ':') {
            continue;
        }
        name = janus_h2_async_copy_lower(stream->pool, header->name, header->name_len);
        if (name == NULL) {
            free(fields);
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 async trailer");
            return -ENOMEM;
        }
        fields[index].name = name;
        fields[index].name_len = header->name_len;
        fields[index].value = header->value;
        fields[index].value_len = header->value_len;
        index++;
    }
    if (janus_buffer_init(&block, 128) != 0) {
        free(fields);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 async trailers");
        return -ENOMEM;
    }
    result = janus_h2_hpack_encode_context(session->encoder, fields, count, &block);
    if (result == 0) {
        result = janus_h2_async_send_header_block(session, janus_buffer_const_data(&block),
                                                  janus_buffer_length(&block), stream->stream_id,
                                                  true, error);
    }
    janus_buffer_free(&block);
    free(fields);
    if (result != 0) {
        return result;
    }
    stream->request_done = true;
    return 0;
}

static int janus_h2_async_flush_requests(janus_h2_async_session_t *session, janus_error_t *error) {
    size_t index;

    if (!session->preface_sent) {
        return 0;
    }
    for (index = 0; index < session->stream_count; index++) {
        janus_h2_async_stream_t *stream = session->streams[index];

        if (stream->headers_sent || stream->failed) {
            continue;
        }
        if (janus_h2_async_send_request_headers(session, stream, error) != 0) {
            return -EIO;
        }
    }
    for (index = 0; index < session->stream_count; index++) {
        janus_h2_async_stream_t *stream = session->streams[index];

        if (stream->failed || !stream->headers_sent || stream->request_done) {
            continue;
        }
        while (stream->body_offset < stream->body_length && session->connection_send_window > 0 &&
               stream->send_window > 0) {
            size_t chunk = stream->body_length - stream->body_offset;
            int64_t available = session->connection_send_window < stream->send_window
                                    ? session->connection_send_window
                                    : stream->send_window;
            bool last;
            int result;

            if ((int64_t)chunk > available) {
                chunk = (size_t)available;
            }
            if (chunk > JANUS_H2_ASYNC_MAX_FRAME) {
                chunk = JANUS_H2_ASYNC_MAX_FRAME;
            }
            if (chunk == 0) {
                break;
            }
            last = stream->body_offset + chunk == stream->body_length &&
                   (stream->request_trailers == NULL || stream->request_trailers->count == 0);
            result = janus_h2_async_append_frame(
                &session->outgoing, JANUS_H2_FRAME_DATA,
                last ? (uint8_t)JANUS_H2_FLAG_END_STREAM : (uint8_t)0, stream->stream_id,
                stream->body + stream->body_offset, chunk);
            if (result != 0) {
                JANUS_ERROR_SET(error, result, "failed to encode HTTP/2 async request body");
                return result;
            }
            stream->body_offset += chunk;
            session->connection_send_window -= (int64_t)chunk;
            stream->send_window -= (int64_t)chunk;
            if (last) {
                stream->request_done = true;
            }
        }
        if (stream->body_offset == stream->body_length && !stream->request_done) {
            if (janus_h2_async_send_request_trailers(session, stream, error) != 0) {
                return -EIO;
            }
        }
    }
    return 0;
}

static int janus_h2_async_session_apply_settings(janus_h2_async_session_t *session,
                                                 const unsigned char *payload, size_t length,
                                                 janus_error_t *error) {
    janus_h2_settings_t settings;
    int result;

    result = janus_h2_settings_parse(payload, length, &settings);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "invalid HTTP/2 async SETTINGS");
        return result;
    }
    if (settings.has_initial_window_size) {
        int64_t delta = (int64_t)settings.initial_window_size -
                        (int64_t)session->peer_settings.initial_window_size;
        size_t index;

        if (delta != 0) {
            for (index = 0; index < session->stream_count; index++) {
                int64_t next = session->streams[index]->send_window + delta;

                if (next > (int64_t)JANUS_H2_ASYNC_MAX_WINDOW) {
                    JANUS_ERROR_SET(error, -ERANGE, "HTTP/2 async stream window overflow");
                    return -ERANGE;
                }
            }
            for (index = 0; index < session->stream_count; index++) {
                session->streams[index]->send_window += delta;
            }
        }
        session->peer_settings.initial_window_size = settings.initial_window_size;
        session->peer_settings.has_initial_window_size = true;
    }
    if (settings.has_max_frame_size) {
        session->peer_settings.max_frame_size = settings.max_frame_size;
        session->peer_settings.has_max_frame_size = true;
    }
    if (settings.has_max_concurrent_streams) {
        session->peer_settings.max_concurrent_streams = settings.max_concurrent_streams;
        session->peer_settings.has_max_concurrent_streams = true;
    }
    if (settings.has_max_header_list_size) {
        session->peer_settings.max_header_list_size = settings.max_header_list_size;
        session->peer_settings.has_max_header_list_size = true;
    }
    if (settings.has_header_table_size) {
        session->peer_settings.header_table_size = settings.header_table_size;
        session->peer_settings.has_header_table_size = true;
    }
    result = janus_h2_async_append_frame(&session->outgoing, JANUS_H2_FRAME_SETTINGS,
                                         JANUS_H2_FLAG_ACK, 0, NULL, 0);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to queue HTTP/2 async SETTINGS ACK");
        return result;
    }
    return 0;
}

static void janus_h2_async_stream_fail(janus_h2_async_stream_t *stream, bool retryable) {
    if (stream == NULL) {
        return;
    }
    stream->failed = true;
    stream->retryable = retryable;
    stream->body_done = true;
}

static int janus_h2_async_session_fail(janus_h2_async_session_t *session, int code, bool retryable,
                                       janus_error_t *error) {
    size_t index;

    if (!session->failed) {
        session->failed = true;
        session->error_code = code;
        session->state = JANUS_H2_ASYNC_CLOSED;
        for (index = 0; index < session->stream_count; index++) {
            janus_h2_async_stream_fail(session->streams[index], retryable);
        }
    }
    if (error != NULL) {
        JANUS_ERROR_SET(error, code, "HTTP/2 async upstream failed");
    }
    return code != 0 ? code : -EIO;
}

static int janus_h2_async_stream_apply_headers(janus_h2_async_stream_t *stream,
                                               const janus_h2_header_field_t *decoded, size_t count,
                                               bool end_stream) {
    bool status_seen = false;
    bool seen_regular = false;
    int status = 0;
    size_t index;

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &decoded[index];

        if (field->name_len == 0) {
            return -EINVAL;
        }
        if (field->name[0] == ':') {
            if (stream->headers_done || status_seen || seen_regular ||
                janus_h2_response_status_parse(field, &status) != 0) {
                return -EINVAL;
            }
            status_seen = true;
            continue;
        }
        seen_regular = true;
        if (!janus_h2_header_fields_valid(field, 1)) {
            return -EINVAL;
        }
    }
    if (status_seen && stream->headers_done) {
        return -EINVAL;
    }
    if (status_seen && status < 200) {
        if (stream->interim_responses >= 8u) {
            return -E2BIG;
        }
        stream->interim_responses++;
        return end_stream ? -EINVAL : 0;
    }
    if (!stream->headers_done && !status_seen) {
        return -EINVAL;
    }
    if (stream->headers_done && !end_stream) {
        return -EINVAL;
    }
    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &decoded[index];
        janus_http_headers_t *target;
        int result;

        if (field->name[0] == ':') {
            continue;
        }
        if (!stream->headers_initialized) {
            janus_http_headers_init(&stream->headers, stream->pool);
            stream->headers_initialized = true;
        }
        target = stream->headers_done ? &stream->trailers : &stream->headers;
        if (stream->headers_done && !stream->trailers_initialized) {
            janus_http_headers_init(&stream->trailers, stream->pool);
            stream->trailers_initialized = true;
            target = &stream->trailers;
        }
        result = janus_http_headers_add(target, field->name, field->name_len, field->value,
                                        field->value_len);
        if (result != 0) {
            return result;
        }
    }
    if (status_seen) {
        stream->status = status;
        stream->bodyless = stream->head_request || status == 204 || status == 304;
        stream->headers_done = true;
    } else {
        stream->trailers_done = true;
    }
    if (end_stream) {
        stream->body_done = true;
        stream->end_stream_received = true;
    }
    return 0;
}

static int janus_h2_async_session_decode_headers(janus_h2_async_session_t *session,
                                                 uint32_t stream_id, bool end_stream,
                                                 janus_error_t *error) {
    janus_h2_header_field_t decoded[128];
    size_t count = 0;
    size_t consumed = 0;
    size_t block_length = janus_buffer_length(&session->header_block);
    janus_h2_async_stream_t *stream;
    int result;

    result = janus_h2_hpack_decode_context(
        session->decoder, janus_buffer_const_data(&session->header_block), block_length, decoded,
        sizeof(decoded) / sizeof(decoded[0]), &count, &consumed, JANUS_H2_ASYNC_MAX_HEADER_LIST);
    janus_buffer_clear(&session->header_block);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "invalid HTTP/2 async headers");
        return result;
    }
    if (consumed != block_length) {
        JANUS_ERROR_SET(error, -EINVAL, "trailing data in HTTP/2 async header block");
        return -EINVAL;
    }
    stream = janus_h2_async_find_stream(session, stream_id);
    if (stream == NULL || stream->failed) {
        return 0;
    }
    result = janus_h2_async_stream_apply_headers(stream, decoded, count, end_stream);
    if (result != 0) {
        janus_metrics_record_upstream_protocol_error();
        JANUS_ERROR_SET(error, result, "invalid HTTP/2 async response headers");
    }
    return result;
}

static int janus_h2_async_session_handle_frame(janus_h2_async_session_t *session,
                                               const janus_h2_frame_header_t *header,
                                               const unsigned char *payload, janus_error_t *error) {
    int result = 0;

    switch (header->type) {
        case JANUS_H2_FRAME_SETTINGS:
            if ((header->flags & JANUS_H2_FLAG_ACK) != 0) {
                if (header->length != 0) {
                    return -EINVAL;
                }
                session->settings_acked = true;
            } else {
                result =
                    janus_h2_async_session_apply_settings(session, payload, header->length, error);
            }
            break;
        case JANUS_H2_FRAME_WINDOW_UPDATE: {
            uint32_t increment = (((uint32_t)payload[0] & 0x7fu) << 24) |
                                 ((uint32_t)payload[1] << 16) | ((uint32_t)payload[2] << 8) |
                                 (uint32_t)payload[3];

            if (increment == 0) {
                return -EINVAL;
            }
            if (header->stream_id == 0) {
                if (session->connection_send_window + (int64_t)increment >
                    (int64_t)JANUS_H2_ASYNC_MAX_WINDOW) {
                    return -ERANGE;
                }
                session->connection_send_window += (int64_t)increment;
            } else {
                janus_h2_async_stream_t *stream =
                    janus_h2_async_find_stream(session, header->stream_id);

                if (stream != NULL && !stream->failed) {
                    if (stream->send_window + (int64_t)increment >
                        (int64_t)JANUS_H2_ASYNC_MAX_WINDOW) {
                        return -ERANGE;
                    }
                    stream->send_window += (int64_t)increment;
                }
            }
            break;
        }
        case JANUS_H2_FRAME_PING:
            if ((header->flags & JANUS_H2_FLAG_ACK) == 0) {
                result = janus_h2_async_append_frame(&session->outgoing, JANUS_H2_FRAME_PING,
                                                     JANUS_H2_FLAG_ACK, 0, payload, 8);
            }
            break;
        case JANUS_H2_FRAME_GOAWAY: {
            uint32_t last_stream_id = 0;
            uint32_t error_code = 0;
            const unsigned char *debug = NULL;
            size_t debug_len = 0;
            size_t index;

            result = janus_h2_goaway_parse(payload, header->length, &last_stream_id, &error_code,
                                           &debug, &debug_len);
            (void)debug;
            (void)debug_len;
            if (result != 0) {
                return result;
            }
            session->goaway = true;
            session->goaway_last_stream_id = last_stream_id;
            session->state = JANUS_H2_ASYNC_DRAINING;
            for (index = 0; index < session->stream_count; index++) {
                janus_h2_async_stream_t *stream = session->streams[index];

                if (stream->stream_id > last_stream_id) {
                    janus_h2_async_stream_fail(stream, true);
                }
            }
            break;
        }
        case JANUS_H2_FRAME_HEADERS: {
            size_t offset = 0;
            size_t padding = 0;
            size_t fragment_len;

            if ((header->flags & JANUS_H2_FLAG_PADDED) != 0) {
                padding = (size_t)payload[0];
                offset = 1;
            }
            if ((header->flags & JANUS_H2_FLAG_PRIORITY) != 0) {
                offset += 5;
            }
            if (offset > header->length || padding > header->length - offset) {
                return -EINVAL;
            }
            fragment_len = header->length - offset - padding;
            if (fragment_len >
                JANUS_H2_ASYNC_MAX_HEADER_BLOCK - janus_buffer_length(&session->header_block)) {
                return -E2BIG;
            }
            if (janus_buffer_append(&session->header_block, payload + offset, fragment_len) != 0) {
                return -ENOMEM;
            }
            session->continuation_end_stream = (header->flags & JANUS_H2_FLAG_END_STREAM) != 0;
            if ((header->flags & JANUS_H2_FLAG_END_HEADERS) != 0) {
                session->continuation_active = false;
                session->continuation_count = 0;
                session->continuation_bytes = 0;
                result = janus_h2_async_session_decode_headers(
                    session, header->stream_id, session->continuation_end_stream, error);
            } else {
                session->continuation_active = true;
                session->continuation_stream_id = header->stream_id;
                session->continuation_count = 1;
                session->continuation_bytes = fragment_len;
            }
            break;
        }
        case JANUS_H2_FRAME_CONTINUATION:
            if (!session->continuation_active ||
                header->stream_id != session->continuation_stream_id) {
                return -EINVAL;
            }
            if (session->continuation_count >= JANUS_H2_ASYNC_MAX_CONTINUATIONS ||
                header->length > JANUS_H2_ASYNC_MAX_HEADER_BLOCK - session->continuation_bytes) {
                return -E2BIG;
            }
            session->continuation_count++;
            session->continuation_bytes += header->length;
            if (janus_buffer_append(&session->header_block, payload, header->length) != 0) {
                return -ENOMEM;
            }
            if ((header->flags & JANUS_H2_FLAG_END_HEADERS) != 0) {
                session->continuation_active = false;
                session->continuation_count = 0;
                session->continuation_bytes = 0;
                result = janus_h2_async_session_decode_headers(
                    session, header->stream_id, session->continuation_end_stream, error);
            }
            break;
        case JANUS_H2_FRAME_DATA: {
            size_t offset = 0;
            size_t padding = 0;
            size_t data_len;
            int64_t size = (int64_t)header->length;
            janus_h2_async_stream_t *stream;

            if ((header->flags & JANUS_H2_FLAG_PADDED) != 0) {
                padding = (size_t)payload[0];
                offset = 1;
            }
            if (offset > header->length || padding > header->length - offset) {
                return -EINVAL;
            }
            data_len = header->length - offset - padding;
            if (size > session->connection_recv_window) {
                return -ERANGE;
            }
            session->connection_recv_window -= size;
            if (session->connection_recv_window < (int64_t)JANUS_H2_ASYNC_CONNECTION_WINDOW / 2) {
                uint32_t increment = (uint32_t)((int64_t)JANUS_H2_ASYNC_CONNECTION_WINDOW -
                                                session->connection_recv_window);

                result = janus_h2_window_update_encode(&session->outgoing, 0, increment);
                if (result == 0) {
                    session->connection_recv_window = (int64_t)JANUS_H2_ASYNC_CONNECTION_WINDOW;
                }
            }
            stream = janus_h2_async_find_stream(session, header->stream_id);
            if (stream != NULL && !stream->failed && stream->headers_done) {
                if (stream->bodyless && data_len != 0) {
                    return -EINVAL;
                }
                if (size > stream->recv_window) {
                    return -ERANGE;
                }
                stream->recv_window -= size;
                if (data_len != 0 &&
                    janus_buffer_append(&stream->body_pending, payload + offset, data_len) != 0) {
                    return -ENOMEM;
                }
                if ((header->flags & JANUS_H2_FLAG_END_STREAM) != 0) {
                    stream->body_done = true;
                    stream->end_stream_received = true;
                } else if (data_len != header->length) {
                    uint32_t padding_total = (uint32_t)(header->length - data_len);

                    result = janus_h2_window_update_encode(&session->outgoing, header->stream_id,
                                                           padding_total);
                    if (result != 0) {
                        return result;
                    }
                    stream->recv_window += (int64_t)padding_total;
                }
            } else if ((header->flags & JANUS_H2_FLAG_END_STREAM) != 0 && stream != NULL) {
                stream->body_done = true;
                stream->end_stream_received = true;
            }
            break;
        }
        case JANUS_H2_FRAME_RST_STREAM: {
            janus_h2_async_stream_t *stream =
                janus_h2_async_find_stream(session, header->stream_id);
            uint32_t error_code = 0;

            if (header->length >= 4u) {
                error_code = ((uint32_t)payload[0] << 24) | ((uint32_t)payload[1] << 16) |
                             ((uint32_t)payload[2] << 8) | (uint32_t)payload[3];
            }
            if (stream != NULL && !stream->failed) {
                janus_h2_async_stream_fail(stream, error_code == JANUS_H2_ERROR_REFUSED_STREAM);
            }
            break;
        }
        default:
            break;
    }
    return result;
}

static int janus_h2_async_session_read(janus_h2_async_session_t *session, janus_error_t *error) {
    for (;;) {
        unsigned char scratch[8192];
        size_t bytes_read = 0;
        int result = janus_io_read(&session->io, scratch, sizeof(scratch), &bytes_read);

        if (result == 0) {
            if (bytes_read == 0) {
                return janus_h2_async_session_fail(session, -ECONNRESET, true, error);
            }
            if (janus_buffer_append(&session->incoming, scratch, bytes_read) != 0) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering HTTP/2 async input");
                return -ENOMEM;
            }
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            return 0;
        }
        return janus_h2_async_session_fail(session, result, true, error);
    }
}

static int janus_h2_async_session_process(janus_h2_async_session_t *session, janus_error_t *error) {
    for (;;) {
        const unsigned char *data = janus_buffer_const_data(&session->incoming);
        size_t available = janus_buffer_length(&session->incoming);
        janus_h2_frame_header_t frame;
        const unsigned char *payload;
        int result;

        if (available < 9u) {
            return 0;
        }
        result = janus_h2_frame_header_parse(data, available, JANUS_H2_ASYNC_MAX_FRAME, &frame);
        if (result != 0) {
            return janus_h2_async_session_fail(session, result == -E2BIG ? -E2BIG : -EINVAL, false,
                                               error);
        }
        if (available < (size_t)frame.length + 9u) {
            return 0;
        }
        payload = data + 9;
        result = janus_h2_frame_validate(&frame, payload, frame.length);
        if (result != 0) {
            return janus_h2_async_session_fail(session, -EINVAL, false, error);
        }
        if (session->continuation_active && (frame.type != JANUS_H2_FRAME_CONTINUATION ||
                                             frame.stream_id != session->continuation_stream_id)) {
            return janus_h2_async_session_fail(session, -EINVAL, false, error);
        }
        result = janus_h2_async_session_handle_frame(session, &frame, payload, error);
        if (result != 0) {
            return janus_h2_async_session_fail(session, result, false, error);
        }
        janus_buffer_consume(&session->incoming, (size_t)frame.length + 9u);
    }
}

static int janus_h2_async_session_write(janus_h2_async_session_t *session, janus_error_t *error) {
    while (janus_buffer_length(&session->outgoing) != 0) {
        size_t written = 0;
        int result = janus_io_write(&session->io, janus_buffer_const_data(&session->outgoing),
                                    janus_buffer_length(&session->outgoing), &written);

        if (result == 0 && written != 0) {
            janus_buffer_consume(&session->outgoing, written);
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            return 0;
        }
        return janus_h2_async_session_fail(session, result != 0 ? result : -EIO, true, error);
    }
    return 0;
}

static int janus_h2_async_session_connect_finish(janus_h2_async_session_t *session,
                                                 janus_error_t *error) {
    int result = janus_net_connect_finish(session->fd, error);

    if (result != 0) {
        return janus_h2_async_session_fail(session, result, true, error);
    }
    session->state = JANUS_H2_ASYNC_OPEN;
    return 0;
}

int janus_h2_async_session_step(janus_h2_async_session_t *session, bool readable, bool writable,
                                janus_error_t *error) {
    int result = 0;

    if (session == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 async session");
        return -EINVAL;
    }
    session->generation++;
    if (session->state == JANUS_H2_ASYNC_CLOSED || session->failed) {
        return session->failed ? -EIO : 0;
    }
    if (session->state == JANUS_H2_ASYNC_CONNECTING) {
        if (!writable) {
            return 0;
        }
        result = janus_h2_async_session_connect_finish(session, error);
        if (result != 0) {
            return result;
        }
    }
    if (session->state == JANUS_H2_ASYNC_TLS_HANDSHAKE) {
#if defined(JANUS_TLS)
        bool done = false;
        bool want_write = false;

        if (!readable && !writable) {
            return 0;
        }
        result = janus_tls_client_handshake((janus_tls_connection_t *)session->io.tls, &done,
                                            &want_write, error);
        if (result != 0) {
            return janus_h2_async_session_fail(session, result, true, error);
        }
        session->tls_want_write = want_write;
        if (!done) {
            return 0;
        }
        session->tls_handshake_done = true;
        session->state = JANUS_H2_ASYNC_OPEN;
#else
        return janus_h2_async_session_fail(session, -ENOTSUP, false, error);
#endif
    }
    if (!session->preface_sent) {
        result = janus_h2_async_session_write_preface(session, error);
        if (result != 0) {
            return janus_h2_async_session_fail(session, result, true, error);
        }
    }
    result = janus_h2_async_flush_requests(session, error);
    if (result != 0) {
        return janus_h2_async_session_fail(session, result, true, error);
    }
    if (writable || janus_buffer_length(&session->outgoing) != 0) {
        result = janus_h2_async_session_write(session, error);
        if (result != 0) {
            return result;
        }
    }
    if (readable) {
        result = janus_h2_async_session_read(session, error);
        if (result != 0) {
            return result;
        }
        result = janus_h2_async_session_process(session, error);
        if (result != 0) {
            return result;
        }
        result = janus_h2_async_flush_requests(session, error);
        if (result != 0) {
            return janus_h2_async_session_fail(session, result, true, error);
        }
        if (janus_buffer_length(&session->outgoing) != 0) {
            result = janus_h2_async_session_write(session, error);
            if (result != 0) {
                return result;
            }
        }
    }
    if (session->state == JANUS_H2_ASYNC_DRAINING && session->stream_count == 0) {
        session->state = JANUS_H2_ASYNC_CLOSED;
    }
    return 0;
}

static int janus_h2_async_build_request_fields(janus_h2_async_stream_t *stream,
                                               const janus_http_request_t *request,
                                               const char *scheme, janus_error_t *error) {
    janus_h2_header_field_t *fields;
    size_t field_count = 0;
    size_t index;
    const janus_http_header_t *header;
    char *path = NULL;
    size_t path_len = 0;
    char *method;
    size_t method_len;
    char *authority;
    size_t authority_len;

    if (!janus_h2_async_build_path(request, stream->pool, &path, &path_len)) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory building HTTP/2 async path");
        return -ENOMEM;
    }
    if (request->method_name != NULL) {
        method = janus_h2_async_copy_lower(stream->pool, request->method_name, request->method_len);
        method_len = request->method_len;
    } else {
        const char *method_name = janus_http_method_name(request->method);

        method_len = method_name != NULL ? strlen(method_name) : 0;
        method = method_name != NULL
                     ? janus_h2_async_copy_lower(stream->pool, method_name, method_len)
                     : NULL;
    }
    authority = janus_h2_async_copy_lower(stream->pool, request->host, request->host_len);
    authority_len = request->host_len;
    if (method == NULL || authority == NULL || method_len == 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 async request fields");
        return -ENOMEM;
    }
    for (header = request->headers.head; header != NULL; header = header->next) {
        if (!janus_h2_async_skip_header(header->name, header->name_len) &&
            !(request->request_id != NULL &&
              janus_http_header_name_equals(header->name, header->name_len, "x-request-id"))) {
            field_count++;
        }
    }
    fields = (janus_h2_header_field_t *)calloc(field_count + 5u, sizeof(*fields));
    if (fields == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 async request");
        return -ENOMEM;
    }
    fields[0] = (janus_h2_header_field_t){":method", 7, method, method_len};
    fields[1] = (janus_h2_header_field_t){":scheme", 7, scheme, strlen(scheme)};
    fields[2] = (janus_h2_header_field_t){":authority", 10, authority, authority_len};
    fields[3] = (janus_h2_header_field_t){":path", 5, path, path_len};
    index = 4;
    for (header = request->headers.head; header != NULL; header = header->next) {
        char *name;

        if (janus_h2_async_skip_header(header->name, header->name_len) ||
            (request->request_id != NULL &&
             janus_http_header_name_equals(header->name, header->name_len, "x-request-id"))) {
            continue;
        }
        if (index >= field_count + 5u) {
            free(fields);
            JANUS_ERROR_SET(error, -EOVERFLOW, "HTTP/2 async request header overflow");
            return -EOVERFLOW;
        }
        name = janus_h2_async_copy_lower(stream->pool, header->name, header->name_len);
        if (name == NULL) {
            free(fields);
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 async header name");
            return -ENOMEM;
        }
        fields[index].name = name;
        fields[index].name_len = header->name_len;
        fields[index].value = header->value;
        fields[index].value_len = header->value_len;
        index++;
    }
    if (request->request_id != NULL) {
        fields[index].name = "x-request-id";
        fields[index].name_len = 12;
        fields[index].value = request->request_id;
        fields[index].value_len = request->request_id_len;
        index++;
    }
    stream->request_fields = fields;
    stream->request_field_count = index;
    return 0;
}

int janus_h2_async_session_start_stream(janus_h2_async_session_t *session,
                                        const janus_http_request_t *request, const char *scheme,
                                        const unsigned char *body, size_t body_length,
                                        const janus_http_headers_t *trailers, janus_pool_t *pool,
                                        janus_h2_async_stream_t **stream_out,
                                        janus_error_t *error) {
    janus_h2_async_stream_t *stream;

    if (session == NULL || request == NULL || scheme == NULL || pool == NULL ||
        stream_out == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 async stream arguments");
        return -EINVAL;
    }
    if (session->failed || session->goaway) {
        JANUS_ERROR_SET(error, -ECONNRESET, "HTTP/2 async session is not usable");
        return -ECONNRESET;
    }
    if (session->next_stream_id > 0x7fffffffu) {
        JANUS_ERROR_SET(error, -E2BIG, "HTTP/2 async stream ids exhausted");
        return -E2BIG;
    }
    if (session->stream_count == session->stream_capacity) {
        size_t capacity = session->stream_capacity == 0 ? 8u : session->stream_capacity * 2u;
        janus_h2_async_stream_t **streams;

        if (capacity < session->stream_capacity ||
            capacity > SIZE_MAX / sizeof(*session->streams)) {
            JANUS_ERROR_SET(error, -E2BIG, "too many HTTP/2 async streams");
            return -E2BIG;
        }
        streams = (janus_h2_async_stream_t **)realloc((void *)session->streams,
                                                      capacity * sizeof(*session->streams));
        if (streams == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory tracking HTTP/2 async streams");
            return -ENOMEM;
        }
        session->streams = streams;
        session->stream_capacity = capacity;
    }
    stream = (janus_h2_async_stream_t *)calloc(1, sizeof(*stream));
    if (stream == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/2 async stream");
        return -ENOMEM;
    }
    stream->session = session;
    stream->pool = pool;
    stream->stream_id = session->next_stream_id;
    stream->body = body;
    stream->body_length = body_length;
    stream->head_request = request->method == JANUS_HTTP_METHOD_HEAD;
    stream->request_trailers = trailers;
    stream->send_window = (int64_t)session->peer_settings.initial_window_size;
    stream->recv_window = JANUS_H2_ASYNC_INITIAL_STREAM_WINDOW;
    janus_http_headers_init(&stream->headers, pool);
    stream->headers_initialized = true;
    if (janus_buffer_init(&stream->body_pending, 4096) != 0) {
        free(stream);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory allocating HTTP/2 async body buffer");
        return -ENOMEM;
    }
    stream->body_pending_initialized = true;
    if (janus_h2_async_build_request_fields(stream, request, scheme, error) != 0) {
        janus_buffer_free(&stream->body_pending);
        free(stream);
        return -EIO;
    }
    session->next_stream_id += 2u;
    session->streams[session->stream_count++] = stream;
    session->last_used_ns = janus_monotonic_ns();
    *stream_out = stream;
    return 0;
}

janus_socket_t janus_h2_async_session_fd(const janus_h2_async_session_t *session) {
    return session != NULL ? session->fd : JANUS_INVALID_SOCKET;
}

bool janus_h2_async_session_want_read(const janus_h2_async_session_t *session) {
    if (session == NULL || session->failed || session->state == JANUS_H2_ASYNC_CLOSED) {
        return false;
    }
    if (session->state == JANUS_H2_ASYNC_CONNECTING) {
        return false;
    }
    if (session->state == JANUS_H2_ASYNC_TLS_HANDSHAKE) {
        return true;
    }
    if (janus_buffer_length(&session->incoming) != 0) {
        return true;
    }
    return session->stream_count != 0 || !session->settings_acked;
}

bool janus_h2_async_session_want_write(const janus_h2_async_session_t *session) {
    if (session == NULL || session->failed || session->state == JANUS_H2_ASYNC_CLOSED) {
        return false;
    }
    if (session->state == JANUS_H2_ASYNC_CONNECTING) {
        return true;
    }
    if (session->state == JANUS_H2_ASYNC_TLS_HANDSHAKE) {
        return session->tls_want_write;
    }
    return janus_buffer_length(&session->outgoing) != 0 || !session->preface_sent;
}

uint64_t janus_h2_async_session_generation(const janus_h2_async_session_t *session) {
    return session != NULL ? session->generation : 0;
}

bool janus_h2_async_session_is_open(const janus_h2_async_session_t *session) {
    return session != NULL && session->state == JANUS_H2_ASYNC_OPEN && !session->failed &&
           !session->goaway;
}

bool janus_h2_async_stream_headers_ready(const janus_h2_async_stream_t *stream) {
    return stream != NULL && stream->headers_done;
}

bool janus_h2_async_stream_body_done(const janus_h2_async_stream_t *stream) {
    return stream != NULL && stream->body_done && janus_buffer_length(&stream->body_pending) == 0;
}

size_t janus_h2_async_stream_pending_body(const janus_h2_async_stream_t *stream) {
    return stream != NULL ? janus_buffer_length(&stream->body_pending) : 0;
}

size_t janus_h2_async_stream_body_bytes_sent(const janus_h2_async_stream_t *stream) {
    return stream != NULL ? stream->body_offset : 0;
}

bool janus_h2_async_stream_done(const janus_h2_async_stream_t *stream) {
    return stream != NULL &&
           ((stream->body_done && janus_buffer_length(&stream->body_pending) == 0) ||
            stream->failed);
}

bool janus_h2_async_stream_failed(const janus_h2_async_stream_t *stream, bool *retryable) {
    if (stream == NULL || !stream->failed) {
        return false;
    }
    if (retryable != NULL) {
        *retryable = stream->retryable;
    }
    return true;
}

int janus_h2_async_stream_status(const janus_h2_async_stream_t *stream) {
    return stream != NULL ? stream->status : 0;
}

const janus_http_headers_t *janus_h2_async_stream_headers(const janus_h2_async_stream_t *stream) {
    return stream != NULL && stream->headers_initialized ? &stream->headers : NULL;
}

const janus_http_headers_t *janus_h2_async_stream_trailers(const janus_h2_async_stream_t *stream) {
    return stream != NULL && stream->trailers_initialized ? &stream->trailers : NULL;
}

int janus_h2_async_stream_read_body(janus_h2_async_stream_t *stream, void *buffer, size_t capacity,
                                    size_t *produced, bool *done, janus_error_t *error) {
    size_t length;

    if (stream == NULL || produced == NULL || done == NULL || (capacity != 0 && buffer == NULL)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 async body read arguments");
        return -EINVAL;
    }
    *produced = 0;
    *done = false;
    length = janus_buffer_length(&stream->body_pending);
    if (length != 0 && capacity != 0) {
        size_t take = length < capacity ? length : capacity;

        memcpy(buffer, janus_buffer_const_data(&stream->body_pending), take);
        janus_buffer_consume(&stream->body_pending, take);
        *produced = take;
        if (!stream->end_stream_received && !stream->failed && take != 0) {
            int result = janus_h2_window_update_encode(&stream->session->outgoing,
                                                       stream->stream_id, (uint32_t)take);

            if (result != 0) {
                JANUS_ERROR_SET(error, result, "failed to queue HTTP/2 async WINDOW_UPDATE");
                return result;
            }
            stream->recv_window += (int64_t)take;
        }
    }
    *done = stream->body_done && janus_buffer_length(&stream->body_pending) == 0;
    return 0;
}

void janus_h2_async_session_release_stream(janus_h2_async_stream_t *stream) {
    janus_h2_async_session_t *session;

    if (stream == NULL) {
        return;
    }
    session = stream->session;
    if (stream->body_pending_initialized) {
        janus_buffer_free(&stream->body_pending);
    }
    free(stream->request_fields);
    if (session != NULL) {
        if (!stream->body_done && !stream->failed && session->state == JANUS_H2_ASYNC_OPEN) {
            janus_error_t local_error;

            (void)janus_h2_rst_stream_encode(&session->outgoing, stream->stream_id,
                                             JANUS_H2_ERROR_CANCEL);
            janus_error_clear(&local_error);
            (void)janus_h2_async_session_write(session, &local_error);
            session->discard = true;
        }
        janus_h2_async_remove_stream(session, stream);
        session->last_used_ns = janus_monotonic_ns();
        if (session->stream_count == 0 &&
            (session->state != JANUS_H2_ASYNC_OPEN || session->failed || session->goaway ||
             session->discard || janus_buffer_length(&session->outgoing) != 0)) {
            janus_h2_async_session_destroy(session);
        }
    }
    free(stream);
}

void janus_h2_async_shutdown(void) {
    janus_h2_async_context_t *context;

    janus_h2_async_registry_acquire();
    context = janus_h2_async_registry;
    janus_h2_async_registry = NULL;
    janus_h2_async_registry_release();
    while (context != NULL) {
        janus_h2_async_context_t *next = context->next;
        janus_h2_async_session_t *session = context->sessions;

        context->sessions = NULL;
        while (session != NULL) {
            janus_h2_async_session_t *session_next = session->next;

            session->next = NULL;
            janus_h2_async_session_destroy(session);
            session = session_next;
        }
        if (context == janus_h2_async_thread_context) {
            janus_h2_async_thread_context = NULL;
        }
        free(context);
        context = next;
    }
}
