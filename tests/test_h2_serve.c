#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/h2.h"
#include "janus/http/h2_serve.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
#include "janus/platform/net.h"
#include "janus/platform/thread.h"

typedef struct jt_h2_serve_server {
    janus_socket_t fd;
    const janus_router_t *router;
    const unsigned char *prefix;
    size_t prefix_len;
    const janus_http_limits_t *limits;
    atomic_bool done;
    int result;
} jt_h2_serve_server_t;

static int jt_h2_serve_main(void *argument) {
    jt_h2_serve_server_t *server = (jt_h2_serve_server_t *)argument;
    janus_io_t io;
    janus_error_t error;

    janus_io_init(&io, server->fd);
    janus_error_clear(&error);
    server->result = janus_h2_serve_prefix(server->router, &io, "test", NULL, server->limits,
                                           server->prefix, server->prefix_len, &error);
    atomic_store_explicit(&server->done, true, memory_order_release);
    return 0;
}

int test_h2_serve_respond(void) {
    janus_h2_header_field_t request_fields[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},
    };
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    const char *paths[] = {"/"};
    janus_match_set_t match;
    janus_respond_config_t respond;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server_config;
    janus_pool_t *config_pool = NULL;
    janus_router_t *router = NULL;
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_buffer_t request;
    janus_buffer_t block;
    janus_buffer_t response;
    janus_error_t error;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server_fd = JANUS_INVALID_SOCKET;
    jt_h2_serve_server_t server;
    janus_thread_t thread;
    unsigned char frame_header[9];
    uint16_t port = 0;
    char peer[64];
    bool thread_started = false;
    bool done = false;
    size_t offset = 0;
    size_t consumed = 0;
    int result = 1;

#define JT_H2_SERVE_CHECK(condition)                                                               \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2 serve check failed: %s\n", __FILE__, __LINE__,      \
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
    atomic_init(&server.done, false);
    match.paths = paths;
    match.path_count = 1;
    respond.status = 200;
    respond.body = "ok";
    respond.body_len = 2;
    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond = respond;
    route.matches = &match;
    route.match_count = 1;
    route.handlers = &handler;
    route.handler_count = 1;
    server_config.routes = &route;
    server_config.route_count = 1;

    JT_H2_SERVE_CHECK(janus_net_init() == 0);
    config_pool = janus_pool_create(0);
    JT_H2_SERVE_CHECK(config_pool != NULL);
    router = janus_router_create(config_pool, &server_config, &error);
    JT_H2_SERVE_CHECK(router != NULL);
    JT_H2_SERVE_CHECK(janus_buffer_init(&request, 256) == 0);
    JT_H2_SERVE_CHECK(janus_buffer_init(&block, 64) == 0);
    JT_H2_SERVE_CHECK(janus_buffer_init(&response, 4096) == 0);
    JT_H2_SERVE_CHECK(janus_h2_hpack_context_init(&encoder, 4096) == 0);
    JT_H2_SERVE_CHECK(janus_h2_hpack_context_init(&decoder, 4096) == 0);
    JT_H2_SERVE_CHECK(janus_h2_hpack_encode_context(
                          encoder, request_fields,
                          sizeof(request_fields) / sizeof(request_fields[0]), &block) == 0);
    JT_H2_SERVE_CHECK(janus_buffer_append(&request, JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN) == 0);
    JT_H2_SERVE_CHECK(janus_buffer_append(&request, client_settings, sizeof(client_settings)) == 0);
    {
        janus_h2_frame_header_t header;

        header.length = (uint32_t)janus_buffer_length(&block);
        header.type = JANUS_H2_FRAME_HEADERS;
        header.flags = JANUS_H2_FLAG_END_HEADERS | JANUS_H2_FLAG_END_STREAM;
        header.stream_id = 1;
        JT_H2_SERVE_CHECK(janus_h2_frame_header_encode(&header, frame_header) == 0);
    }
    JT_H2_SERVE_CHECK(janus_buffer_append(&request, frame_header, sizeof(frame_header)) == 0);
    JT_H2_SERVE_CHECK(janus_buffer_append(&request, janus_buffer_const_data(&block),
                                          janus_buffer_length(&block)) == 0);

    JT_H2_SERVE_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2_SERVE_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_H2_SERVE_CHECK(janus_net_connect("127.0.0.1", port, false, &client, &error) == 0);
    JT_H2_SERVE_CHECK(janus_net_accept(listener, &server_fd, peer, sizeof(peer), &error) == 0);
    (void)janus_net_set_recv_timeout(client, 5000);
    (void)janus_net_set_send_timeout(client, 5000);
    (void)janus_net_set_recv_timeout(server_fd, 5000);
    (void)janus_net_set_send_timeout(server_fd, 5000);

    server.fd = server_fd;
    server.router = router;
    server.prefix = janus_buffer_const_data(&request);
    server.prefix_len = 10;
    JT_H2_SERVE_CHECK(janus_thread_create(&thread, jt_h2_serve_main, &server) == 0);
    thread_started = true;

    JT_H2_SERVE_CHECK(janus_io_write(&(janus_io_t){.fd = client},
                                     janus_buffer_const_data(&request) + server.prefix_len,
                                     janus_buffer_length(&request) - server.prefix_len,
                                     &consumed) == 0);
    while (!done) {
        unsigned char scratch[4096];
        size_t bytes_read = 0;

        JT_H2_SERVE_CHECK(
            janus_io_read(&(janus_io_t){.fd = client}, scratch, sizeof(scratch), &bytes_read) == 0);
        JT_H2_SERVE_CHECK(bytes_read != 0);
        JT_H2_SERVE_CHECK(janus_buffer_append(&response, scratch, bytes_read) == 0);
        while (offset + 9u <= janus_buffer_length(&response)) {
            janus_h2_frame_header_t header;
            const unsigned char *data = janus_buffer_const_data(&response);

            JT_H2_SERVE_CHECK(janus_h2_frame_header_parse(data + offset,
                                                          janus_buffer_length(&response) - offset,
                                                          16384, &header) == 0);
            if (janus_buffer_length(&response) - offset < (size_t)header.length + 9u) {
                break;
            }
            if (header.type == JANUS_H2_FRAME_HEADERS) {
                janus_h2_header_field_t fields[8];
                size_t field_count = 0;

                JT_H2_SERVE_CHECK(
                    janus_h2_hpack_decode_context(decoder, data + offset + 9u, header.length,
                                                  fields, 8, &field_count, &consumed, 65536) == 0);
                JT_H2_SERVE_CHECK(field_count == 4);
                JT_H2_SERVE_CHECK(fields[0].name_len == 7);
                JT_H2_SERVE_CHECK(memcmp(fields[0].name, ":status", 7) == 0);
                JT_H2_SERVE_CHECK(fields[0].value_len == 3);
                JT_H2_SERVE_CHECK(memcmp(fields[0].value, "200", 3) == 0);
                JT_H2_SERVE_CHECK(fields[3].name_len == 12);
                JT_H2_SERVE_CHECK(memcmp(fields[3].name, "x-request-id", 12) == 0);
            }
            if (header.type == JANUS_H2_FRAME_DATA &&
                (header.flags & JANUS_H2_FLAG_END_STREAM) != 0) {
                JT_H2_SERVE_CHECK(header.length == 2);
                JT_H2_SERVE_CHECK(memcmp(data + offset + 9u, "ok", 2) == 0);
                done = true;
            }
            offset += header.length + 9u;
        }
    }
    result = 0;

cleanup:
    if (thread_started) {
        janus_net_close(client);
        client = JANUS_INVALID_SOCKET;
        (void)janus_thread_join(&thread);
    }
    if (encoder != NULL) {
        janus_h2_hpack_context_destroy(encoder);
    }
    if (decoder != NULL) {
        janus_h2_hpack_context_destroy(decoder);
    }
    if (router != NULL) {
        janus_router_destroy(router);
    }
    if (config_pool != NULL) {
        janus_pool_destroy(config_pool);
    }
    janus_buffer_free(&response);
    janus_buffer_free(&block);
    janus_buffer_free(&request);
    janus_net_close(client);
    janus_net_close(server_fd);
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_H2_SERVE_CHECK
    return result;
}

int test_h2_serve_settings_timeout(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    janus_http_limits_t limits;
    jt_h2_serve_server_t server;
    janus_io_t client_io;
    janus_error_t error;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server_fd = JANUS_INVALID_SOCKET;
    janus_thread_t thread;
    unsigned char input[1024];
    size_t used = 0;
    uint16_t port = 0;
    char peer[64];
    bool thread_started = false;
    bool saw_goaway = false;
    int result = 1;

#define JT_H2_SETTINGS_CHECK(condition)                                                            \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2 settings check failed: %s\n", __FILE__, __LINE__,   \
                          #condition);                                                             \
            goto cleanup;                                                                          \
        }                                                                                          \
    } while (0)

    memset(&server, 0, sizeof(server));
    atomic_init(&server.done, false);
    janus_http_limits_defaults(&limits);
    limits.h2_settings_timeout_ms = 80;
    JT_H2_SETTINGS_CHECK(janus_net_init() == 0);
    JT_H2_SETTINGS_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2_SETTINGS_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_H2_SETTINGS_CHECK(janus_net_connect("127.0.0.1", port, false, &client, &error) == 0);
    JT_H2_SETTINGS_CHECK(janus_net_accept(listener, &server_fd, peer, sizeof(peer), &error) == 0);
    (void)janus_net_set_recv_timeout(client, 5000);
    (void)janus_net_set_send_timeout(client, 5000);
    (void)janus_net_set_recv_timeout(server_fd, 5000);
    (void)janus_net_set_send_timeout(server_fd, 5000);
    server.fd = server_fd;
    server.router = NULL;
    server.limits = &limits;
    JT_H2_SETTINGS_CHECK(janus_thread_create(&thread, jt_h2_serve_main, &server) == 0);
    thread_started = true;
    janus_io_init(&client_io, client);
    JT_H2_SETTINGS_CHECK(
        janus_io_write(&client_io, JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN, &used) == 0);
    JT_H2_SETTINGS_CHECK(
        janus_io_write(&client_io, client_settings, sizeof(client_settings), &used) == 0);

    used = 0;
    while (!saw_goaway && used < sizeof(input)) {
        size_t bytes_read = 0;
        size_t offset = 0;

        JT_H2_SETTINGS_CHECK(
            janus_io_read(&client_io, input + used, sizeof(input) - used, &bytes_read) == 0);
        JT_H2_SETTINGS_CHECK(bytes_read != 0);
        used += bytes_read;
        while (offset + 9u <= used) {
            janus_h2_frame_header_t header;

            JT_H2_SETTINGS_CHECK(
                janus_h2_frame_header_parse(input + offset, used - offset, 16384, &header) == 0);
            if (offset + 9u + header.length > used) {
                break;
            }
            if (header.type == JANUS_H2_FRAME_GOAWAY) {
                uint32_t last_stream_id = 0;
                uint32_t error_code = 0;
                const unsigned char *debug = NULL;
                size_t debug_len = 0;

                JT_H2_SETTINGS_CHECK(janus_h2_goaway_parse(input + offset + 9u, header.length,
                                                           &last_stream_id, &error_code, &debug,
                                                           &debug_len) == 0);
                JT_H2_SETTINGS_CHECK(error_code == JANUS_H2_ERROR_SETTINGS_TIMEOUT);
                saw_goaway = true;
            }
            offset += 9u + header.length;
        }
    }
    JT_H2_SETTINGS_CHECK(saw_goaway);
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
    janus_net_close(client);
    janus_net_close(server_fd);
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_H2_SETTINGS_CHECK
    return result;
}

int test_h2_serve_idle_timeout(void) {
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    static const unsigned char settings_ack[] = {0x00, 0x00, 0x00, 0x04, 0x01,
                                                 0x00, 0x00, 0x00, 0x00};
    janus_http_limits_t limits;
    jt_h2_serve_server_t server;
    janus_io_t client_io;
    janus_error_t error;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server_fd = JANUS_INVALID_SOCKET;
    janus_thread_t thread;
    uint16_t port = 0;
    char peer[64];
    size_t written = 0;
    bool thread_started = false;
    bool finished = false;
    int result = 1;

#define JT_H2_IDLE_CHECK(condition)                                                                \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2 idle check failed: %s\n", __FILE__, __LINE__,       \
                          #condition);                                                             \
            goto cleanup;                                                                          \
        }                                                                                          \
    } while (0)

    memset(&server, 0, sizeof(server));
    atomic_init(&server.done, false);
    janus_http_limits_defaults(&limits);
    limits.h2_settings_timeout_ms = 1000;
    limits.h2_idle_timeout_ms = 80;
    JT_H2_IDLE_CHECK(janus_net_init() == 0);
    JT_H2_IDLE_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2_IDLE_CHECK(janus_net_local_port(listener, &port, &error) == 0);
    JT_H2_IDLE_CHECK(janus_net_connect("127.0.0.1", port, false, &client, &error) == 0);
    JT_H2_IDLE_CHECK(janus_net_accept(listener, &server_fd, peer, sizeof(peer), &error) == 0);
    (void)janus_net_set_recv_timeout(client, 5000);
    (void)janus_net_set_send_timeout(client, 5000);
    server.fd = server_fd;
    server.router = NULL;
    server.limits = &limits;
    JT_H2_IDLE_CHECK(janus_thread_create(&thread, jt_h2_serve_main, &server) == 0);
    thread_started = true;
    janus_io_init(&client_io, client);
    JT_H2_IDLE_CHECK(janus_io_write(&client_io, JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN, &written) ==
                     0);
    JT_H2_IDLE_CHECK(
        janus_io_write(&client_io, client_settings, sizeof(client_settings), &written) == 0);
    JT_H2_IDLE_CHECK(janus_io_write(&client_io, settings_ack, sizeof(settings_ack), &written) == 0);

    for (size_t index = 0; index < 100u && !finished; index++) {
        janus_thread_sleep_ms(10);
        finished = atomic_load_explicit(&server.done, memory_order_acquire);
    }
    JT_H2_IDLE_CHECK(finished);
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
    janus_net_close(client);
    janus_net_close(server_fd);
    janus_net_close(listener);
    janus_net_shutdown();
#undef JT_H2_IDLE_CHECK
    return result;
}
