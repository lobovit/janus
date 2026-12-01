#include "janus_test.h"
#include "tests.h"

#include <stdbool.h>
#include <string.h>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"
#endif
#include <openssl/ssl.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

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
    char buffer[4];
    size_t length = 0;

    janus_error_clear(&error);
    server->result = 1;
    if (janus_tls_accept(server->context, server->fd, &connection, &error) != 0) {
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
    SSL_CTX *client_context = NULL;
    SSL *ssl = NULL;
    uint16_t port = 0;
    char peer[64];
    char buffer[4];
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

    client_context = SSL_CTX_new(TLS_client_method());
    JT_TLS_CHECK(client_context != NULL);
    SSL_CTX_set_verify(client_context, SSL_VERIFY_NONE, NULL);
    ssl = SSL_new(client_context);
    JT_TLS_CHECK(ssl != NULL);
    JT_TLS_CHECK(SSL_set_fd(ssl, (int)client) == 1);
    JT_TLS_CHECK(SSL_connect(ssl) == 1);
    JT_TLS_CHECK(SSL_write(ssl, "ping", 4) == 4);
    JT_TLS_CHECK(SSL_read(ssl, buffer, 4) == 4);
    JT_TLS_CHECK(memcmp(buffer, "pong", 4) == 0);
    result = 0;

cleanup:
    if (ssl != NULL) {
        (void)SSL_shutdown(ssl);
        SSL_free(ssl);
    }
    if (client_context != NULL) {
        SSL_CTX_free(client_context);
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
