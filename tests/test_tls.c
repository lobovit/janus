#include "janus_test.h"
#include "tests.h"

#include <stdbool.h>
#include <string.h>

#include "janus/platform/net.h"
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
