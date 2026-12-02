#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/h2_client.h"
#include "janus/http/h2_serve.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
#include "janus/platform/net.h"
#include "janus/platform/thread.h"

typedef struct jt_h2_client_server {
    janus_socket_t fd;
    const janus_router_t *router;
    int result;
} jt_h2_client_server_t;

static int jt_h2_client_server_main(void *argument) {
    jt_h2_client_server_t *server = (jt_h2_client_server_t *)argument;
    janus_io_t io;
    janus_error_t error;

    janus_io_init(&io, server->fd);
    janus_error_clear(&error);
    server->result = janus_h2_serve(server->router, &io, "test", NULL, NULL, &error);
    return 0;
}

int test_h2_client_request(void) {
    const char *paths[] = {"/"};
    janus_match_set_t match;
    janus_respond_config_t respond;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server_config;
    janus_pool_t *pool = NULL;
    janus_router_t *router = NULL;
    janus_h2_client_response_t response;
    janus_http_request_t request;
    janus_error_t error;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server_fd = JANUS_INVALID_SOCKET;
    jt_h2_client_server_t server;
    janus_thread_t thread;
    janus_io_t client_io;
    uint16_t port = 0;
    char peer[64];
    bool thread_started = false;
    int result = 1;

#define JT_H2_CLIENT_CHECK(condition)                                                              \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2 client check failed: %s\n", __FILE__, __LINE__,     \
                          #condition);                                                             \
            goto cleanup;                                                                          \
        }                                                                                          \
    } while (0)

    memset(&match, 0, sizeof(match));
    memset(&respond, 0, sizeof(respond));
    memset(&handler, 0, sizeof(handler));
    memset(&route, 0, sizeof(route));
    memset(&server_config, 0, sizeof(server_config));
    memset(&server, 0, sizeof(server));
    match.paths = paths;
    match.path_count = 1;
    respond.status = 200;
    respond.body = "hello";
    respond.body_len = 5;
    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond = respond;
    route.matches = &match;
    route.match_count = 1;
    route.handlers = &handler;
    route.handler_count = 1;
    server_config.routes = &route;
    server_config.route_count = 1;

    JT_H2_CLIENT_CHECK(janus_net_init() == 0);
    pool = janus_pool_create(0);
    JT_H2_CLIENT_CHECK(pool != NULL);
    router = janus_router_create(pool, &server_config, &error);
    JT_H2_CLIENT_CHECK(router != NULL);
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
    request.version = JANUS_HTTP_VERSION_11;
    janus_h2_client_response_init(&response, pool);

    JT_H2_CLIENT_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2_CLIENT_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_H2_CLIENT_CHECK(janus_net_connect("127.0.0.1", port, false, &client, &error) == 0);
    JT_H2_CLIENT_CHECK(janus_net_accept(listener, &server_fd, peer, sizeof(peer), &error) == 0);
    (void)janus_net_set_recv_timeout(client, 5000);
    (void)janus_net_set_send_timeout(client, 5000);
    (void)janus_net_set_recv_timeout(server_fd, 5000);
    (void)janus_net_set_send_timeout(server_fd, 5000);
    server.fd = server_fd;
    server.router = router;
    JT_H2_CLIENT_CHECK(janus_thread_create(&thread, jt_h2_client_server_main, &server) == 0);
    thread_started = true;

    janus_io_init(&client_io, client);
    JT_H2_CLIENT_CHECK(janus_h2_client_request(&client_io, &request, "http", NULL, 0, NULL, pool,
                                               &response, &error) == 0);
    JT_H2_CLIENT_CHECK(response.status == 200);
    JT_H2_CLIENT_CHECK(janus_buffer_length(&response.body) == 5);
    JT_H2_CLIENT_CHECK(memcmp(janus_buffer_const_data(&response.body), "hello", 5) == 0);
    result = 0;

cleanup:
    if (thread_started) {
        janus_net_close(client);
        client = JANUS_INVALID_SOCKET;
        (void)janus_thread_join(&thread);
        if (server.result != 0) {
            result = 1;
        }
    }
    janus_h2_client_response_destroy(&response);
    if (router != NULL) {
        janus_router_destroy(router);
    }
    if (pool != NULL) {
        janus_pool_destroy(pool);
    }
    janus_net_close(client);
    janus_net_close(server_fd);
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_H2_CLIENT_CHECK
    return result;
}
