#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/h2.h"
#include "janus/http/h2_client.h"
#include "janus/http/h2_serve.h"
#include "janus/http/limits.h"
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
    unsigned char *large_body = NULL;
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
    request.body_mode = JANUS_HTTP_BODY_CONTENT_LENGTH;
    request.content_length = 100000;
    janus_h2_client_response_init(&response, pool);

    large_body = (unsigned char *)malloc(100000);
    JT_H2_CLIENT_CHECK(large_body != NULL);
    memset(large_body, 0x5a, 100000);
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
    JT_H2_CLIENT_CHECK(janus_h2_client_request(&client_io, &request, "http", large_body, 100000,
                                               NULL, pool, &response, &error) == 0);
    JT_H2_CLIENT_CHECK(response.status == 200);
    JT_H2_CLIENT_CHECK(janus_buffer_length(&response.body) == 5);
    JT_H2_CLIENT_CHECK(memcmp(janus_buffer_const_data(&response.body), "hello", 5) == 0);
    (void)janus_io_shutdown_write(&client_io);
    result = 0;

cleanup:
    if (thread_started) {
        janus_net_close(client);
        client = JANUS_INVALID_SOCKET;
        (void)janus_thread_join(&thread);
        if (server.result != 0 && server.result != -ECONNRESET && server.result != -ECONNABORTED) {
            result = 1;
        }
    }
    janus_h2_client_response_destroy(&response);
    free(large_body);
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

typedef struct jt_h2_interim_server {
    janus_socket_t fd;
    int result;
} jt_h2_interim_server_t;

static int jt_h2_write_all(janus_io_t *io, const unsigned char *data, size_t length) {
    size_t written = 0;

    while (written < length) {
        size_t chunk = 0;

        if (janus_io_write(io, data + written, length - written, &chunk) != 0 || chunk == 0) {
            return -1;
        }
        written += chunk;
    }
    return 0;
}

static int jt_h2_append_frame(janus_buffer_t *output, uint8_t type, uint8_t flags,
                              uint32_t stream_id, const unsigned char *payload, size_t length) {
    janus_h2_frame_header_t header;
    unsigned char encoded[9];

    header.length = (uint32_t)length;
    header.type = type;
    header.flags = flags;
    header.stream_id = stream_id;
    if (janus_h2_frame_header_encode(&header, encoded) != 0) {
        return -1;
    }
    if (janus_buffer_append(output, encoded, sizeof(encoded)) != 0) {
        return -1;
    }
    if (length != 0 && janus_buffer_append(output, payload, length) != 0) {
        return -1;
    }
    return 0;
}

static int jt_h2_append_status(janus_buffer_t *output, janus_h2_hpack_context_t *encoder,
                               janus_buffer_t *block, const char *status, uint8_t flags) {
    janus_h2_header_field_t field;

    field.name = ":status";
    field.name_len = 7;
    field.value = status;
    field.value_len = strlen(status);
    janus_buffer_clear(block);
    if (janus_h2_hpack_encode_context(encoder, &field, 1, block) != 0) {
        return -1;
    }
    return jt_h2_append_frame(output, JANUS_H2_FRAME_HEADERS, flags, 1,
                              janus_buffer_const_data(block), janus_buffer_length(block));
}

static int jt_h2_interim_server_main(void *argument) {
    jt_h2_interim_server_t *server = (jt_h2_interim_server_t *)argument;
    janus_h2_settings_t settings;
    janus_h2_hpack_context_t *encoder = NULL;
    janus_buffer_t output;
    janus_buffer_t block;
    janus_io_t io;
    bool output_initialized = false;
    bool block_initialized = false;

    janus_io_init(&io, server->fd);
    janus_h2_settings_defaults(&settings);
    server->result = -1;
    if (janus_buffer_init(&output, 256) != 0) {
        goto cleanup;
    }
    output_initialized = true;
    if (janus_buffer_init(&block, 64) != 0) {
        goto cleanup;
    }
    block_initialized = true;
    if (janus_h2_settings_encode(&settings, &block) != 0 ||
        jt_h2_append_frame(&output, JANUS_H2_FRAME_SETTINGS, 0, 0, janus_buffer_const_data(&block),
                           janus_buffer_length(&block)) != 0 ||
        janus_h2_hpack_context_init(&encoder, 4096) != 0 ||
        jt_h2_append_status(&output, encoder, &block, "100", JANUS_H2_FLAG_END_HEADERS) != 0 ||
        jt_h2_append_status(&output, encoder, &block, "200",
                            JANUS_H2_FLAG_END_HEADERS | JANUS_H2_FLAG_END_STREAM) != 0 ||
        jt_h2_write_all(&io, janus_buffer_const_data(&output), janus_buffer_length(&output)) != 0) {
        goto cleanup;
    }
    server->result = 0;

cleanup:
    if (encoder != NULL) {
        janus_h2_hpack_context_destroy(encoder);
    }
    if (block_initialized) {
        janus_buffer_free(&block);
    }
    if (output_initialized) {
        janus_buffer_free(&output);
    }
    return 0;
}

int test_h2_client_interim_headers(void) {
    janus_pool_t *pool = NULL;
    janus_h2_client_response_t response;
    janus_http_request_t request;
    janus_error_t error;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server_fd = JANUS_INVALID_SOCKET;
    jt_h2_interim_server_t server;
    janus_thread_t thread;
    janus_io_t client_io;
    uint16_t port = 0;
    char peer[64];
    bool thread_started = false;
    bool response_initialized = false;
    int result = 1;

#define JT_H2_INTERIM_CHECK(condition)                                                             \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2 interim check failed: %s\n", __FILE__, __LINE__,    \
                          #condition);                                                             \
            goto cleanup;                                                                          \
        }                                                                                          \
    } while (0)

    memset(&server, 0, sizeof(server));
    JT_H2_INTERIM_CHECK(janus_net_init() == 0);
    pool = janus_pool_create(0);
    JT_H2_INTERIM_CHECK(pool != NULL);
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
    request.body_mode = JANUS_HTTP_BODY_CONTENT_LENGTH;
    request.content_length = 100000;
    janus_h2_client_response_init(&response, pool);
    response_initialized = true;

    JT_H2_INTERIM_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2_INTERIM_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_H2_INTERIM_CHECK(janus_net_connect("127.0.0.1", port, false, &client, &error) == 0);
    JT_H2_INTERIM_CHECK(janus_net_accept(listener, &server_fd, peer, sizeof(peer), &error) == 0);
    (void)janus_net_set_recv_timeout(client, 5000);
    (void)janus_net_set_send_timeout(client, 5000);
    (void)janus_net_set_recv_timeout(server_fd, 5000);
    (void)janus_net_set_send_timeout(server_fd, 5000);
    server.fd = server_fd;
    JT_H2_INTERIM_CHECK(janus_thread_create(&thread, jt_h2_interim_server_main, &server) == 0);
    thread_started = true;

    janus_io_init(&client_io, client);
    JT_H2_INTERIM_CHECK(janus_h2_client_request(&client_io, &request, "http", NULL, 0, NULL, pool,
                                                &response, &error) == 0);
    JT_H2_INTERIM_CHECK(response.status == 200);
    JT_H2_INTERIM_CHECK(response.headers.count == 0);
    JT_H2_INTERIM_CHECK(janus_buffer_length(&response.body) == 0);
    (void)janus_io_shutdown_write(&client_io);
    result = 0;

cleanup:
    if (thread_started) {
        janus_net_close(client);
        client = JANUS_INVALID_SOCKET;
        (void)janus_thread_join(&thread);
        if (server.result != 0 && server.result != -ECONNRESET && server.result != -ECONNABORTED) {
            result = 1;
        }
    }
    if (response_initialized) {
        janus_h2_client_response_destroy(&response);
    }
    if (pool != NULL) {
        janus_pool_destroy(pool);
    }
    janus_net_close(client);
    janus_net_close(server_fd);
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_H2_INTERIM_CHECK
    return result;
}
