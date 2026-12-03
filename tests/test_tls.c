#include "janus_test.h"
#include "tests.h"

#include <stdbool.h>
#include <string.h>

#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/proxy.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"
#include "janus/platform/thread.h"
#include "janus/platform/tls.h"

typedef struct jt_tls_server {
    janus_socket_t fd;
    janus_tls_context_t *context;
    int result;
} jt_tls_server_t;

static int jt_tls_server_main(void *argument) {
    jt_tls_server_t *server = (jt_tls_server_t *)argument;
    janus_tls_connection_t *connection = NULL;
    janus_error_t error;
    const char *alpn = NULL;
    size_t alpn_length = 0;
    char buffer[4];
    size_t length = 0;

    janus_error_clear(&error);
    server->result = 1;
    if (janus_tls_accept(server->context, server->fd, &connection, &error) != 0) {
        return 1;
    }
    if (janus_tls_connection_selected_alpn(connection, &alpn, &alpn_length) != 0 ||
        alpn_length != 2 || memcmp(alpn, "h2", 2) != 0) {
        janus_tls_connection_destroy(connection);
        return 1;
    }
    if (janus_tls_read(connection, buffer, sizeof(buffer), &length) != 0 ||
        length != sizeof(buffer) || memcmp(buffer, "ping", 4) != 0) {
        janus_tls_connection_destroy(connection);
        return 1;
    }
    if (janus_tls_write(connection, "pong", 4, &length) != 0 || length != 4) {
        janus_tls_connection_destroy(connection);
        return 1;
    }
    janus_tls_connection_destroy(connection);
    server->result = 0;
    return 0;
}

int test_tls_handshake(void) {
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server_fd = JANUS_INVALID_SOCKET;
    janus_tls_context_t *context = NULL;
    jt_tls_server_t server;
    janus_thread_t thread;
    janus_error_t error;
    janus_tls_client_context_t *client_context = NULL;
    janus_tls_connection_t *client_connection = NULL;
    uint16_t port = 0;
    char peer[64];
    char buffer[4];
    const char *alpn = NULL;
    size_t alpn_length = 0;
    static const char *const server_alpn[] = {"h2", "http/1.1"};
    static const char *const client_alpn[] = {"http/1.1", "h2"};
    size_t length = 0;
    bool thread_started = false;
    int result = 1;

#define JT_TLS_CHECK(condition)                                                                    \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: TLS check failed: %s\n", __FILE__, __LINE__,           \
                          #condition);                                                             \
            goto cleanup;                                                                          \
        }                                                                                          \
    } while (0)

    memset(&server, 0, sizeof(server));
    server.result = 1;
    janus_error_clear(&error);
    JT_TLS_CHECK(janus_net_init() == 0);
    JT_TLS_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_TLS_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_TLS_CHECK(janus_tls_context_create("tests/fixtures/tls/test-cert.pem",
                                          "tests/fixtures/tls/test-key.pem", &context,
                                          &error) == 0);
    JT_TLS_CHECK(janus_tls_context_set_alpn(context, server_alpn, 2, &error) == 0);
    JT_TLS_CHECK(janus_net_connect("127.0.0.1", port, false, &client, &error) == 0);
    JT_TLS_CHECK(janus_net_accept(listener, &server_fd, peer, sizeof(peer), &error) == 0);
    (void)janus_net_set_recv_timeout(client, 5000);
    (void)janus_net_set_send_timeout(client, 5000);
    (void)janus_net_set_recv_timeout(server_fd, 5000);
    (void)janus_net_set_send_timeout(server_fd, 5000);

    server.fd = server_fd;
    server.context = context;
    JT_TLS_CHECK(janus_thread_create(&thread, jt_tls_server_main, &server) == 0);
    thread_started = true;

    JT_TLS_CHECK(janus_tls_client_context_create(false, &client_context, &error) == 0);
    JT_TLS_CHECK(janus_tls_client_context_set_alpn(client_context, client_alpn, 2, &error) == 0);
    JT_TLS_CHECK(janus_tls_client_connect(client_context, client, "localhost", &client_connection,
                                          &error) == 0);
    JT_TLS_CHECK(janus_tls_connection_selected_alpn(client_connection, &alpn, &alpn_length) == 0);
    JT_TLS_CHECK(alpn_length == 2 && memcmp(alpn, "h2", 2) == 0);
    JT_TLS_CHECK(janus_tls_write(client_connection, "ping", 4, &length) == 0);
    JT_TLS_CHECK(length == 4);
    JT_TLS_CHECK(janus_tls_read(client_connection, buffer, 4, &length) == 0);
    JT_TLS_CHECK(length == 4);
    JT_TLS_CHECK(memcmp(buffer, "pong", 4) == 0);
    result = 0;

cleanup:
    if (client_connection != NULL) {
        janus_tls_connection_destroy(client_connection);
    }
    if (client_context != NULL) {
        janus_tls_client_context_destroy(client_context);
    }
    if (thread_started) {
        (void)janus_thread_join(&thread);
        if (server.result != 0) {
            result = 1;
        }
    }
    if (context != NULL) {
        janus_tls_context_destroy(context);
    }
    janus_net_close(client);
    janus_net_close(server_fd);
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_TLS_CHECK
    return result;
}

typedef struct jt_tls_http_server {
    janus_socket_t fd;
    janus_tls_context_t *context;
    int result;
} jt_tls_http_server_t;

static int jt_tls_http_server_main(void *argument) {
    static const char response[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";
    jt_tls_http_server_t *server = (jt_tls_http_server_t *)argument;
    janus_socket_t fd = JANUS_INVALID_SOCKET;
    janus_tls_connection_t *connection = NULL;
    janus_error_t error;
    char peer[64];
    char request[2048];
    size_t used = 0;
    size_t written = 0;

    janus_error_clear(&error);
    server->result = 1;
    if (janus_net_accept(server->fd, &fd, peer, sizeof(peer), &error) != 0) {
        return 0;
    }
    (void)janus_net_set_recv_timeout(fd, 5000);
    (void)janus_net_set_send_timeout(fd, 5000);
    if (janus_tls_accept(server->context, fd, &connection, &error) != 0) {
        janus_net_close(fd);
        return 0;
    }
    while (used < sizeof(request) - 1u) {
        size_t length = 0;

        if (janus_tls_read(connection, request + used, sizeof(request) - 1u - used, &length) != 0) {
            break;
        }
        if (length == 0) {
            break;
        }
        used += length;
        request[used] = '\0';
        if (strstr(request, "\r\n\r\n") != NULL) {
            break;
        }
    }
    if (strstr(request, "GET /") != NULL &&
        janus_tls_write(connection, response, sizeof(response) - 1u, &written) == 0 &&
        written == sizeof(response) - 1u) {
        server->result = 0;
    }
    janus_tls_connection_destroy(connection);
    janus_net_close(fd);
    return 0;
}

int test_tls_async_proxy(void) {
    static const char *const server_alpn[] = {"http/1.1"};
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_tls_context_t *context = NULL;
    jt_tls_http_server_t server;
    janus_thread_t thread;
    janus_pool_t *pool = NULL;
    janus_upstream_config_t upstream;
    janus_reverse_proxy_config_t proxy;
    janus_http_request_t request;
    janus_proxy_async_t *async = NULL;
    janus_proxy_async_response_t response;
    janus_error_t error;
    char address[64];
    unsigned char body[8];
    size_t body_total = 0;
    uint16_t port = 0;
    bool thread_started = false;
    bool body_done = false;
    int result = 1;

#define JT_TLS_PROXY_CHECK(condition)                                                              \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: TLS proxy check failed: %s\n", __FILE__, __LINE__,     \
                          #condition);                                                             \
            goto cleanup;                                                                          \
        }                                                                                          \
    } while (0)

    memset(&server, 0, sizeof(server));
    server.result = 1;
    janus_error_clear(&error);
    JT_TLS_PROXY_CHECK(janus_net_init() == 0);
    JT_TLS_PROXY_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_TLS_PROXY_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_TLS_PROXY_CHECK(janus_tls_context_create("tests/fixtures/tls/test-cert.pem",
                                                "tests/fixtures/tls/test-key.pem", &context,
                                                &error) == 0);
    JT_TLS_PROXY_CHECK(janus_tls_context_set_alpn(context, server_alpn, 1, &error) == 0);
    server.fd = listener;
    server.context = context;
    JT_TLS_PROXY_CHECK(janus_thread_create(&thread, jt_tls_http_server_main, &server) == 0);
    thread_started = true;

    pool = janus_pool_create(0);
    JT_TLS_PROXY_CHECK(pool != NULL);
    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = port;
    upstream.weight = 1;
    upstream.tls = true;
    upstream.tls_verify = false;
    memset(&proxy, 0, sizeof(proxy));
    proxy.upstreams = &upstream;
    proxy.upstream_count = 1;
    proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    janus_http_request_init(&request, pool);
    request.method = JANUS_HTTP_METHOD_GET;
    request.method_name = "GET";
    request.method_len = 3;
    request.path = "/";
    request.path_len = 1;
    request.host = "example.com";
    request.host_len = 11;
    request.target = "/";
    request.target_len = 1;
    request.target_form = JANUS_HTTP_TARGET_FORM_ORIGIN;
    request.version = JANUS_HTTP_VERSION_11;
    request.keep_alive = true;

    async =
        janus_proxy_async_create(&proxy, &request, NULL, 0, NULL, NULL, false, pool, NULL, &error);
    JT_TLS_PROXY_CHECK(async != NULL);
    while (!body_done) {
        size_t produced = 0;
        JT_TLS_PROXY_CHECK(janus_proxy_async_step(async, false, false, &error) == 0);
        if (janus_proxy_async_headers_ready(async)) {
            JT_TLS_PROXY_CHECK(janus_proxy_async_response(async, &response));
            JT_TLS_PROXY_CHECK(response.status == 200);
        }
        JT_TLS_PROXY_CHECK(janus_proxy_async_read_body(async, body + body_total,
                                                       sizeof(body) - body_total, &produced,
                                                       &body_done, &error) == 0);
        body_total += produced;
        if (body_done) {
            break;
        }
        if (janus_proxy_async_has_buffered(async)) {
            continue;
        }
        {
            janus_poll_entry_t entry = {0};
            int polled;

            entry.fd = janus_proxy_async_fd(async);
            entry.want_read = janus_proxy_async_want_read(async);
            entry.want_write = janus_proxy_async_want_write(async);
            JT_TLS_PROXY_CHECK(entry.want_read || entry.want_write);
            polled = janus_poll_wait(&entry, 1, 5000, &error);
            JT_TLS_PROXY_CHECK(polled > 0);
            JT_TLS_PROXY_CHECK(
                janus_proxy_async_step(async, entry.readable, entry.writable, &error) == 0);
        }
    }
    JT_TLS_PROXY_CHECK(body_total == 2);
    JT_TLS_PROXY_CHECK(memcmp(body, "ok", 2) == 0);
    result = 0;

cleanup:
    if (async != NULL) {
        janus_proxy_async_destroy(async);
    }
    if (thread_started) {
        (void)janus_thread_join(&thread);
        if (server.result != 0) {
            result = 1;
        }
    }
    if (pool != NULL) {
        janus_pool_destroy(pool);
    }
    if (context != NULL) {
        janus_tls_context_destroy(context);
    }
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_TLS_PROXY_CHECK
    return result;
}
