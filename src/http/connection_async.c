#include "janus/http/connection_async.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/body.h"
#include "janus/http/method.h"
#include "janus/http/parser.h"
#include "janus/http/proxy.h"
#include "janus/http/response.h"
#include "janus/http/status.h"
#include "janus/platform/net.h"
#include "janus/server/metrics.h"
#if defined(JANUS_TLS)
#include "janus/platform/tls.h"
#endif

#define JANUS_H1_ASYNC_READ_CHUNK 16384u
#define JANUS_H1_ASYNC_INPUT_HIGH (256u * 1024u)
#define JANUS_H1_ASYNC_OUTPUT_HIGH (256u * 1024u)

typedef enum janus_h1_async_state {
    JANUS_H1_ASYNC_READ_HEADERS = 0,
    JANUS_H1_ASYNC_READ_BODY,
    JANUS_H1_ASYNC_PROXY,
} janus_h1_async_state_t;

struct janus_http_conn_async {
    const janus_server_config_t *server;
    const janus_router_t *router;
    janus_io_t *io;
    const char *peer;
    janus_logger_t *logger;
    janus_http_limits_t limits;
    uint32_t idle_timeout_ms;
    janus_pool_t *pool;
    janus_http_parser_t parser;
    janus_buffer_t input;
    janus_buffer_t output;
    janus_buffer_t request_body;
    janus_http_body_decoder_t decoder;
    bool decoder_initialized;
    const janus_http_request_t *request;
    janus_proxy_async_t *proxy;
    janus_http_response_t response;
    bool response_initialized;
    bool response_started;
    bool response_ended;
    bool keep_alive;
    bool request_active;
    bool down_eof;
    bool finished;
    bool drain;
    bool metrics_recorded;
    int response_status;
    uint64_t last_activity_ns;
    uint64_t request_start_ns;
    janus_h1_async_state_t state;
};

static void janus_h1_async_touch(janus_http_conn_async_t *conn) {
    conn->last_activity_ns = janus_monotonic_ns();
}

static bool janus_h1_async_idle_expired(const janus_http_conn_async_t *conn) {
    if (conn->idle_timeout_ms == 0) {
        return false;
    }
    return janus_monotonic_ns() - conn->last_activity_ns >
           ((uint64_t)conn->idle_timeout_ms * 1000000ULL);
}

static int janus_h1_async_collect_body(void *context, const unsigned char *data, size_t length) {
    janus_buffer_t *buffer = (janus_buffer_t *)context;

    if (data == NULL && length > 0) {
        return -1;
    }
    return janus_buffer_append(buffer, data, length) == 0 ? 0 : -1;
}

static int janus_h1_async_flush(janus_http_conn_async_t *conn, janus_error_t *error) {
    while (janus_buffer_length(&conn->output) != 0) {
        size_t written = 0;
        int result = janus_io_write(conn->io, janus_buffer_const_data(&conn->output),
                                    janus_buffer_length(&conn->output), &written);

        if (result == 0 && written != 0) {
            janus_buffer_consume(&conn->output, written);
            janus_h1_async_touch(conn);
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            return 0;
        }
        JANUS_ERROR_SET(error, result != 0 ? result : -EIO, "client write failed");
        return result != 0 ? result : -EIO;
    }
    return 0;
}

static int janus_h1_async_read(janus_http_conn_async_t *conn, janus_error_t *error) {
    while (janus_buffer_length(&conn->input) < JANUS_H1_ASYNC_INPUT_HIGH) {
        unsigned char scratch[JANUS_H1_ASYNC_READ_CHUNK];
        size_t bytes_read = 0;
        int result = janus_io_read(conn->io, scratch, sizeof(scratch), &bytes_read);

        if (result == 0) {
            if (bytes_read == 0) {
                conn->down_eof = true;
                return 0;
            }
            if (janus_buffer_append(&conn->input, scratch, bytes_read) != 0) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering client input");
                return -ENOMEM;
            }
            janus_h1_async_touch(conn);
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            return 0;
        }
        JANUS_ERROR_SET(error, result, "client read failed");
        return result;
    }
    return 0;
}

static int janus_h1_async_begin_error(janus_http_conn_async_t *conn, int status, bool keep_alive,
                                      bool head_only) {
    enum janus_http_version version =
        conn->request != NULL ? conn->request->version : JANUS_HTTP_VERSION_11;

    janus_buffer_clear(&conn->output);
    if (janus_http_build_error_response(&conn->output, status, version, keep_alive, head_only) !=
        0) {
        conn->finished = true;
        return -EIO;
    }
    conn->response_status = status;
    conn->response_started = true;
    conn->response_ended = true;
    conn->keep_alive = keep_alive;
    janus_h1_async_touch(conn);
    return 0;
}

static int janus_h1_async_route(janus_http_conn_async_t *conn, janus_error_t *error) {
    size_t route_index = 0;
    bool head_only = conn->request->method == JANUS_HTTP_METHOD_HEAD;

    if (janus_router_match(conn->router, conn->request, &route_index) != 0) {
        return janus_h1_async_begin_error(conn, 404, conn->keep_alive, head_only);
    }
    {
        const janus_route_config_t *route = janus_router_route(conn->router, route_index);
        const janus_handler_config_t *handler =
            route != NULL && route->handler_count > 0 ? &route->handlers[0] : NULL;

        if (handler == NULL) {
            return janus_h1_async_begin_error(conn, 500, false, head_only);
        }
        if (handler->type == JANUS_HANDLER_RESPOND) {
            janus_buffer_clear(&conn->output);
            if (janus_http_response_init(&conn->response, &conn->output, conn->pool,
                                         conn->request->version, conn->keep_alive,
                                         head_only) != 0 ||
                janus_http_response_set_status(&conn->response, handler->as.respond.status) != 0 ||
                janus_http_response_add_header(&conn->response, "Content-Type", 12,
                                               "text/plain; charset=utf-8", 25) != 0 ||
                janus_http_response_set_content_length(&conn->response,
                                                       handler->as.respond.body_len) != 0 ||
                (conn->request->request_id != NULL &&
                 janus_http_response_add_header(&conn->response, "X-Request-ID", 12,
                                                conn->request->request_id,
                                                conn->request->request_id_len) != 0) ||
                janus_http_response_send_headers(&conn->response) != 0 ||
                janus_http_response_write(&conn->response, handler->as.respond.body,
                                          handler->as.respond.body_len) != 0 ||
                janus_http_response_end(&conn->response) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to build client response");
                conn->finished = true;
                return -EIO;
            }
            conn->response_initialized = true;
            conn->response_started = true;
            conn->response_ended = true;
            conn->response_status = handler->as.respond.status;
            janus_h1_async_touch(conn);
            return 0;
        }
        if (handler->type == JANUS_HANDLER_REVERSE_PROXY) {
            const janus_http_headers_t *trailers =
                conn->decoder_initialized ? janus_http_body_trailers(&conn->decoder) : NULL;

            conn->proxy = janus_proxy_async_create(
                &handler->as.reverse_proxy, conn->request,
                janus_buffer_length(&conn->request_body) != 0
                    ? janus_buffer_const_data(&conn->request_body)
                    : NULL,
                janus_buffer_length(&conn->request_body), trailers, conn->peer,
                conn->io->tls != NULL, conn->pool, conn->logger, error);
            if (conn->proxy == NULL) {
                int status =
                    error != NULL && error->code == -ETIMEDOUT
                        ? 504
                        : (error != NULL && error->code == -ENOTSUP
                               ? 501
                               : (error != NULL && error->code == -EHOSTUNREACH ? 503 : 502));
                janus_metrics_record_upstream_error();
                return janus_h1_async_begin_error(conn, status, false, head_only);
            }
            conn->state = JANUS_H1_ASYNC_PROXY;
            janus_h1_async_touch(conn);
            return 0;
        }
        return janus_h1_async_begin_error(conn, 501, false, head_only);
    }
}

#if defined(JANUS_TLS)
static bool janus_h1_async_host_matches_sni(const char *host, size_t host_len, const char *sni) {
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

static int janus_h1_async_start_request(janus_http_conn_async_t *conn, janus_error_t *error) {
    conn->request = janus_http_parser_request(&conn->parser);
    janus_http_request_assign_id((janus_http_request_t *)conn->request);
    conn->request_start_ns = janus_monotonic_ns();
#if defined(JANUS_TLS)
    if (conn->server != NULL && conn->server->tls_client_auth != JANUS_TLS_CLIENT_AUTH_NONE &&
        conn->io != NULL && conn->io->tls != NULL) {
        const char *sni = janus_tls_connection_servername((janus_tls_connection_t *)conn->io->tls);

        if (!janus_h1_async_host_matches_sni(conn->request->host, conn->request->host_len, sni)) {
            conn->keep_alive = false;
            return janus_h1_async_begin_error(conn, 421, false,
                                              conn->request->method == JANUS_HTTP_METHOD_HEAD);
        }
    }
#endif
    conn->keep_alive = conn->request->keep_alive;
    conn->request_active = true;
    if (conn->request->expect_continue && conn->request->body_mode != JANUS_HTTP_BODY_NONE) {
        static const char response[] = "HTTP/1.1 100 Continue\r\n\r\n";

        if (janus_buffer_append(&conn->output, response, sizeof(response) - 1u) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory building 100-continue");
            conn->finished = true;
            return -ENOMEM;
        }
    }
    if (conn->request->body_mode != JANUS_HTTP_BODY_NONE) {
        if (janus_http_body_decoder_init(&conn->decoder, conn->request->body_mode,
                                         conn->request->content_length, &conn->limits,
                                         conn->pool) != 0) {
            int status = janus_http_body_error_status(&conn->decoder);

            janus_http_body_decoder_destroy(&conn->decoder);
            if (status < 400) {
                status = 400;
            }
            return janus_h1_async_begin_error(conn, status, false,
                                              conn->request->method == JANUS_HTTP_METHOD_HEAD);
        }
        conn->decoder_initialized = true;
        conn->state = JANUS_H1_ASYNC_READ_BODY;
        return 0;
    }
    return janus_h1_async_route(conn, error);
}

static int janus_h1_async_copy_trailers(janus_http_conn_async_t *conn) {
    const janus_http_headers_t *trailers = janus_proxy_async_trailers(conn->proxy);
    const janus_http_header_t *header;

    if (trailers == NULL) {
        return 0;
    }
    for (header = trailers->head; header != NULL; header = header->next) {
        if (janus_http_response_add_trailer(&conn->response, header->name, header->name_len,
                                            header->value, header->value_len) != 0) {
            return -EIO;
        }
    }
    return 0;
}

static int janus_h1_async_proxy(janus_http_conn_async_t *conn, bool up_readable, bool up_writable,
                                bool *progressed, janus_error_t *error) {
    bool head_only = conn->request->method == JANUS_HTTP_METHOD_HEAD;
    int result;

    *progressed = false;
    result = janus_proxy_async_step(conn->proxy, up_readable, up_writable, error);
    if (result != 0) {
        int status = result == -ETIMEDOUT
                         ? 504
                         : (result == -ENOTSUP ? 501 : (result == -EHOSTUNREACH ? 503 : 502));

        janus_metrics_record_upstream_error();
        if (conn->response_started) {
            janus_proxy_async_destroy(conn->proxy);
            conn->proxy = NULL;
            conn->finished = true;
            return 0;
        }
        janus_proxy_async_destroy(conn->proxy);
        conn->proxy = NULL;
        *progressed = true;
        return janus_h1_async_begin_error(conn, status, false, head_only);
    }
    if (!conn->response_started && janus_proxy_async_headers_ready(conn->proxy)) {
        janus_proxy_async_response_t proxy_response;
        bool started = false;

        if (janus_proxy_async_begin_http1(conn->proxy, conn->request, &conn->response,
                                          &conn->output, conn->pool, &started, error) != 0) {
            if (!started) {
                janus_proxy_async_destroy(conn->proxy);
                conn->proxy = NULL;
                *progressed = true;
                return janus_h1_async_begin_error(conn, 502, false, head_only);
            }
            janus_proxy_async_destroy(conn->proxy);
            conn->proxy = NULL;
            conn->finished = true;
            return 0;
        }
        conn->response_initialized = true;
        conn->response_started = true;
        conn->response_status =
            janus_proxy_async_response(conn->proxy, &proxy_response) ? proxy_response.status : 200;
        *progressed = true;
    }
    while (conn->proxy != NULL && !conn->response_ended &&
           janus_buffer_length(&conn->output) < JANUS_H1_ASYNC_OUTPUT_HIGH) {
        unsigned char chunk[8192];
        size_t produced = 0;
        bool done = false;

        result =
            janus_proxy_async_read_body(conn->proxy, chunk, sizeof(chunk), &produced, &done, error);
        if (result != 0) {
            janus_metrics_record_upstream_error();
            if (conn->response_started) {
                janus_proxy_async_destroy(conn->proxy);
                conn->proxy = NULL;
                conn->finished = true;
                return 0;
            }
            janus_proxy_async_destroy(conn->proxy);
            conn->proxy = NULL;
            *progressed = true;
            return janus_h1_async_begin_error(conn, 502, false, head_only);
        }
        if (produced != 0) {
            if (janus_http_response_write(&conn->response, chunk, produced) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to write client response body");
                janus_proxy_async_destroy(conn->proxy);
                conn->proxy = NULL;
                conn->finished = true;
                return 0;
            }
            *progressed = true;
        }
        if (done) {
            if (janus_h1_async_copy_trailers(conn) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to copy response trailers");
                janus_proxy_async_destroy(conn->proxy);
                conn->proxy = NULL;
                conn->finished = true;
                return 0;
            }
            if (janus_http_response_end(&conn->response) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to finish client response");
                janus_proxy_async_destroy(conn->proxy);
                conn->proxy = NULL;
                conn->finished = true;
                return 0;
            }
            janus_proxy_async_destroy(conn->proxy);
            conn->proxy = NULL;
            conn->response_ended = true;
            *progressed = true;
            break;
        }
        if (produced == 0) {
            break;
        }
    }
    if (*progressed) {
        janus_h1_async_touch(conn);
    }
    return 0;
}

static void janus_h1_async_reset(janus_http_conn_async_t *conn) {
    if (conn->proxy != NULL) {
        janus_proxy_async_destroy(conn->proxy);
        conn->proxy = NULL;
    }
    if (conn->decoder_initialized) {
        janus_http_body_decoder_destroy(&conn->decoder);
        conn->decoder_initialized = false;
    }
    janus_pool_reset(conn->pool);
    janus_http_parser_reset(&conn->parser);
    janus_buffer_clear(&conn->output);
    janus_buffer_clear(&conn->request_body);
    memset(&conn->response, 0, sizeof(conn->response));
    conn->request = NULL;
    conn->response_initialized = false;
    conn->response_started = false;
    conn->response_ended = false;
    conn->keep_alive = true;
    conn->request_active = false;
    conn->metrics_recorded = false;
    conn->response_status = 0;
    conn->request_start_ns = 0;
    conn->state = JANUS_H1_ASYNC_READ_HEADERS;
}

janus_http_conn_async_t *janus_http_conn_async_create(const janus_server_config_t *server,
                                                      const janus_router_t *router, janus_io_t *io,
                                                      const char *peer, janus_logger_t *logger,
                                                      const janus_http_limits_t *limits,
                                                      uint32_t idle_timeout_ms,
                                                      const unsigned char *prefix,
                                                      size_t prefix_length, janus_error_t *error) {
    janus_http_conn_async_t *conn;

    if (server == NULL || router == NULL || io == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/1.1 async connection arguments");
        return NULL;
    }
    conn = (janus_http_conn_async_t *)calloc(1, sizeof(*conn));
    if (conn == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP/1.1 async connection");
        return NULL;
    }
    conn->server = server;
    conn->router = router;
    conn->io = io;
    conn->peer = peer;
    conn->logger = logger;
    conn->idle_timeout_ms = idle_timeout_ms;
    if (limits == NULL) {
        janus_http_limits_defaults(&conn->limits);
    } else {
        conn->limits = *limits;
    }
    conn->pool = janus_pool_create(0);
    if (conn->pool == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating connection pool");
        goto fail;
    }
    if (janus_http_parser_init(&conn->parser, conn->pool, &conn->limits) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP parser");
        goto fail;
    }
    if (janus_buffer_init(&conn->input, 4096) != 0 || janus_buffer_init(&conn->output, 4096) != 0 ||
        janus_buffer_init(&conn->request_body, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating connection buffers");
        goto fail;
    }
    if (prefix_length != 0) {
        if (prefix == NULL || janus_buffer_append(&conn->input, prefix, prefix_length) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering connection prefix");
            goto fail;
        }
    }
    conn->state = JANUS_H1_ASYNC_READ_HEADERS;
    conn->keep_alive = true;
    janus_h1_async_touch(conn);
    (void)janus_net_set_nonblocking(io->fd, true);
    return conn;

fail:
    janus_http_conn_async_destroy(conn);
    return NULL;
}

void janus_http_conn_async_destroy(janus_http_conn_async_t *conn) {
    if (conn == NULL) {
        return;
    }
    if (conn->proxy != NULL) {
        janus_proxy_async_destroy(conn->proxy);
    }
    if (conn->decoder_initialized) {
        janus_http_body_decoder_destroy(&conn->decoder);
    }
    janus_buffer_free(&conn->request_body);
    janus_buffer_free(&conn->output);
    janus_buffer_free(&conn->input);
    janus_http_parser_destroy(&conn->parser);
    janus_pool_destroy(conn->pool);
    free(conn);
}

size_t janus_http_conn_async_poll(janus_http_conn_async_t *conn, janus_poll_entry_t *entries,
                                  size_t capacity) {
    size_t count = 0;

    if (conn == NULL || entries == NULL || capacity == 0 || conn->finished) {
        return 0;
    }
    entries[0] = (janus_poll_entry_t){0};
    entries[0].fd = conn->io->fd;
    entries[0].want_read =
        (conn->state == JANUS_H1_ASYNC_READ_HEADERS || conn->state == JANUS_H1_ASYNC_READ_BODY) &&
        !conn->down_eof;
    entries[0].want_write = janus_buffer_length(&conn->output) != 0;
    count = 1;
    if (conn->proxy != NULL && capacity > 1) {
        janus_socket_t proxy_fd = janus_proxy_async_fd(conn->proxy);

        if (janus_net_is_valid(proxy_fd)) {
            entries[1] = (janus_poll_entry_t){0};
            entries[1].fd = proxy_fd;
            entries[1].want_read = janus_proxy_async_want_read(conn->proxy);
            entries[1].want_write = janus_proxy_async_want_write(conn->proxy);
            count = 2;
        }
    }
    return count;
}

int janus_http_conn_async_step(janus_http_conn_async_t *conn, const janus_poll_entry_t *entries,
                               size_t count, janus_error_t *error) {
    bool down_readable;
    bool up_readable;
    bool up_writable;

    if (conn == NULL || entries == NULL || count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/1.1 async step arguments");
        return -EINVAL;
    }
    if (conn->finished) {
        return 0;
    }
    down_readable = entries[0].readable || entries[0].error;
    up_readable = count > 1 && entries[1].readable;
    up_writable = count > 1 && (entries[1].writable || entries[1].error);
    for (;;) {
        int result;
        bool progressed = false;

        if (janus_buffer_length(&conn->output) != 0) {
            result = janus_h1_async_flush(conn, error);
            if (result != 0) {
                conn->finished = true;
                return result;
            }
            if (janus_buffer_length(&conn->output) != 0) {
                return 0;
            }
        }
        if (conn->response_ended && !conn->metrics_recorded) {
            if (conn->logger != NULL) {
                const char *request_id = conn->request != NULL && conn->request->request_id != NULL
                                             ? conn->request->request_id
                                             : "-";
                size_t request_id_len = conn->request != NULL && conn->request->request_id != NULL
                                            ? conn->request->request_id_len
                                            : 1u;
                uint64_t duration_ms =
                    conn->request_start_ns != 0
                        ? (janus_monotonic_ns() - conn->request_start_ns) / 1000000ULL
                        : 0;
                char client_subject[256] = "-";
                char client_issuer[256] = "-";
                char client_fingerprint[128] = "-";
                int client_verify = -1;

                (void)client_issuer;
#if defined(JANUS_TLS)
                if (conn->io != NULL && conn->io->tls != NULL) {
                    (void)janus_tls_connection_client_certificate(
                        (janus_tls_connection_t *)conn->io->tls, client_subject,
                        sizeof(client_subject), client_issuer, sizeof(client_issuer),
                        client_fingerprint, sizeof(client_fingerprint), &client_verify);
                }
#endif
                JANUS_LOG_INFO(
                    conn->logger, "http",
                    "%s \"%.*s %.*s\" %d %llums id=%.*s client_verify=%d "
                    "subject=%s fingerprint=%s",
                    conn->peer != NULL ? conn->peer : "-",
                    (int)(conn->request != NULL ? conn->request->method_len : 0),
                    conn->request != NULL && conn->request->method_name != NULL
                        ? conn->request->method_name
                        : "",
                    (int)(conn->request != NULL ? conn->request->target_len : 0),
                    conn->request != NULL && conn->request->target != NULL ? conn->request->target
                                                                           : "",
                    conn->response_status, (unsigned long long)duration_ms, (int)request_id_len,
                    request_id, client_verify, client_subject, client_fingerprint);
            }
            janus_metrics_record_request(conn->response_status);
            conn->metrics_recorded = true;
        }
        if (conn->response_ended) {
            if (!conn->keep_alive || conn->drain) {
                conn->finished = true;
                return 0;
            }
            janus_h1_async_reset(conn);
            continue;
        }
        if (conn->drain && conn->state == JANUS_H1_ASYNC_READ_HEADERS && !conn->request_active &&
            janus_buffer_length(&conn->input) == 0) {
            conn->finished = true;
            return 0;
        }
        if (janus_h1_async_idle_expired(conn)) {
            conn->finished = true;
            return 0;
        }
        switch (conn->state) {
            case JANUS_H1_ASYNC_READ_HEADERS:
                if (down_readable) {
                    result = janus_h1_async_read(conn, error);
                    down_readable = false;
                    if (result != 0) {
                        conn->finished = true;
                        return result;
                    }
                }
                for (;;) {
                    size_t consumed = 0;
                    int parse_result = janus_http_parser_execute(
                        &conn->parser, (const char *)janus_buffer_const_data(&conn->input),
                        janus_buffer_length(&conn->input), &consumed);

                    janus_buffer_consume(&conn->input, consumed);
                    if (parse_result == JANUS_HTTP_PARSE_HEADERS_DONE) {
                        result = janus_h1_async_start_request(conn, error);
                        if (result != 0) {
                            conn->finished = true;
                            return result;
                        }
                        progressed = true;
                        break;
                    }
                    if (parse_result == JANUS_HTTP_PARSE_ERROR) {
                        int status = janus_http_parser_error_status(&conn->parser);

                        if (status < 400) {
                            status = 400;
                        }
                        result = janus_h1_async_begin_error(conn, status, false, false);
                        if (result != 0) {
                            conn->finished = true;
                            return result;
                        }
                        progressed = true;
                        break;
                    }
                    if (conn->down_eof) {
                        conn->finished = true;
                        return 0;
                    }
                    break;
                }
                if (!progressed) {
                    return 0;
                }
                break;
            case JANUS_H1_ASYNC_READ_BODY: {
                size_t consumed = 0;
                int body_result;

                if (down_readable) {
                    result = janus_h1_async_read(conn, error);
                    down_readable = false;
                    if (result != 0) {
                        conn->finished = true;
                        return result;
                    }
                }
                if (janus_buffer_length(&conn->input) == 0) {
                    if (conn->down_eof) {
                        conn->finished = true;
                    }
                    return 0;
                }
                body_result =
                    janus_http_body_decode(&conn->decoder, janus_buffer_const_data(&conn->input),
                                           janus_buffer_length(&conn->input), &consumed,
                                           janus_h1_async_collect_body, &conn->request_body);
                janus_buffer_consume(&conn->input, consumed);
                if (body_result == JANUS_HTTP_BODY_DONE) {
                    result = janus_h1_async_route(conn, error);
                    if (result != 0) {
                        conn->finished = true;
                        return result;
                    }
                    progressed = true;
                } else if (body_result == JANUS_HTTP_BODY_ERROR) {
                    int status = janus_http_body_error_status(&conn->decoder);

                    if (status < 400) {
                        status = 400;
                    }
                    result = janus_h1_async_begin_error(
                        conn, status, false, conn->request->method == JANUS_HTTP_METHOD_HEAD);
                    if (result != 0) {
                        conn->finished = true;
                        return result;
                    }
                    progressed = true;
                } else if (consumed == 0) {
                    if (conn->down_eof) {
                        conn->finished = true;
                        return 0;
                    }
                    return 0;
                } else {
                    progressed = true;
                }
                break;
            }
            case JANUS_H1_ASYNC_PROXY:
                result = janus_h1_async_proxy(conn, up_readable, up_writable, &progressed, error);
                up_readable = false;
                up_writable = false;
                if (result != 0) {
                    conn->finished = true;
                    return result;
                }
                if (!progressed) {
                    return 0;
                }
                break;
            default:
                conn->finished = true;
                return 0;
        }
        if (!progressed) {
            return 0;
        }
    }
}

bool janus_http_conn_async_finished(const janus_http_conn_async_t *conn) {
    return conn == NULL || conn->finished;
}

void janus_http_conn_async_set_drain(janus_http_conn_async_t *conn, bool drain) {
    if (conn != NULL) {
        conn->drain = drain;
    }
}
