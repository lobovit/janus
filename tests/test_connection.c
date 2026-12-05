#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/connection.h"
#include "janus/http/h2_serve.h"
#include "janus/http/proxy.h"
#include "janus/http/router.h"
#include "janus/platform/io.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"
#include "janus/platform/thread.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#endif

typedef struct jt_connection_pair {
    janus_socket_t listener;
    janus_socket_t client;
    janus_socket_t server;
    janus_io_t client_io;
    janus_io_t server_io;
    char peer[64];
} jt_connection_pair_t;

static int jt_connection_pair_open(jt_connection_pair_t *pair) {
    janus_error_t error;
    uint16_t port = 0;

    memset(pair, 0, sizeof(*pair));
    pair->listener = JANUS_INVALID_SOCKET;
    pair->client = JANUS_INVALID_SOCKET;
    pair->server = JANUS_INVALID_SOCKET;

    if (janus_net_init() != 0) {
        return -1;
    }
    janus_error_clear(&error);
    if (janus_net_listen("127.0.0.1", 0, 4, &pair->listener, &error) != 0 ||
        janus_net_local_port(pair->listener, &port, &error) != 0 ||
        janus_net_connect("127.0.0.1", port, false, &pair->client, &error) != 0 ||
        janus_net_accept(pair->listener, &pair->server, pair->peer, sizeof(pair->peer), &error) !=
            0) {
        return -1;
    }

    (void)janus_net_set_recv_timeout(pair->client, 5000);
    (void)janus_net_set_send_timeout(pair->client, 5000);
    (void)janus_net_set_recv_timeout(pair->server, 5000);
    (void)janus_net_set_send_timeout(pair->server, 5000);
    janus_io_init(&pair->client_io, pair->client);
    janus_io_init(&pair->server_io, pair->server);
    return 0;
}

static void jt_connection_pair_close(jt_connection_pair_t *pair) {
    janus_net_close(pair->client);
    janus_net_close(pair->server);
    janus_net_close(pair->listener);
    janus_net_shutdown();
}

static bool jt_connection_buffer_contains(const janus_buffer_t *buffer, const char *needle) {
    size_t needle_len = strlen(needle);
    const unsigned char *data = janus_buffer_const_data(buffer);
    size_t length = janus_buffer_length(buffer);
    size_t index;

    if (needle_len == 0) {
        return true;
    }
    if (data == NULL || length < needle_len) {
        return false;
    }
    for (index = 0; index + needle_len <= length; index++) {
        if (memcmp(data + index, needle, needle_len) == 0) {
            return true;
        }
    }
    return false;
}

static int jt_connection_read_all(janus_io_t *io, janus_buffer_t *output) {
    unsigned char scratch[4096];

    for (;;) {
        size_t bytes_read = 0;
        int result = janus_io_read(io, scratch, sizeof(scratch), &bytes_read);

        if (result == -EAGAIN || result == -ETIMEDOUT) {
            return -1;
        }
        if (result != 0) {
            return result;
        }
        if (bytes_read == 0) {
            return 0;
        }
        if (janus_buffer_append(output, scratch, bytes_read) != 0) {
            return -1;
        }
    }
}

static int jt_connection_write(janus_io_t *io, const char *data) {
    size_t length = strlen(data);
    size_t written = 0;
    int result = janus_io_write(io, data, length, &written);

    if (result != 0 || written != length) {
        return -1;
    }
    return 0;
}

int test_connection_respond(void) {
    static const char request[] =
        "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    janus_buffer_t response;

    JT_ASSERT_NOT_NULL(pool);

    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond.status = 200;
    handler.as.respond.body = "hello";
    handler.as.respond.body_len = 5;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    janus_error_clear(&error);
    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
    JT_ASSERT(jt_connection_buffer_contains(&response, "hello"));
    janus_buffer_free(&response);

    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

int test_connection_keep_alive(void) {
    static const char requests[] =
        "GET /one HTTP/1.1\r\nHost: example.com\r\n\r\n"
        "GET /two HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    janus_buffer_t response;
    const unsigned char *data;
    size_t length;
    size_t index;
    size_t matches = 0;

    JT_ASSERT_NOT_NULL(pool);

    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond.status = 200;
    handler.as.respond.body = "ok";
    handler.as.respond.body_len = 2;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    janus_error_clear(&error);
    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, requests), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    data = janus_buffer_const_data(&response);
    length = janus_buffer_length(&response);
    for (index = 0; index + 15u <= length; index++) {
        if (memcmp(data + index, "HTTP/1.1 200 OK", 15) == 0) {
            matches++;
            index += 14u;
        }
    }
    JT_ASSERT_EQ_U64(matches, 2);
    janus_buffer_free(&response);

    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

int test_connection_body_and_errors(void) {
    static const char body_request[] = "POST / HTTP/1.1\r\nHost: example.com\r\nContent-Length: "
                                       "5\r\nConnection: close\r\n\r\nhello";
    static const char bad_request[] =
        "GET / HTTP/1.1\r\nHost : example.com\r\nConnection: close\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    janus_buffer_t response;

    JT_ASSERT_NOT_NULL(pool);

    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond.status = 200;
    handler.as.respond.body = "ok";
    handler.as.respond.body_len = 2;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    janus_error_clear(&error);
    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);

    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, body_request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);
    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
    janus_buffer_free(&response);
    jt_connection_pair_close(&pair);

    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, bad_request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);
    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 400 Bad Request\r\n"));
    janus_buffer_free(&response);
    jt_connection_pair_close(&pair);

    janus_pool_destroy(pool);
    return 0;
}

int test_connection_reverse_proxy_failure(void) {
    janus_http_proxy_shutdown();
    static const char request[] =
        "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    janus_buffer_t response;

    JT_ASSERT_NOT_NULL(pool);

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    janus_error_clear(&error);
    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);
    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 502 Bad Gateway\r\n"));
    janus_buffer_free(&response);

    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

typedef struct jt_mock_upstream {
    janus_socket_t listener;
    const char *response;
    size_t response_len;
    const char *retry_response;
    size_t retry_response_len;
    int connections;
    int requests_per_connection;
    int close_first;
    int connections_served;
    int requests_served;
    char request[8192];
    size_t request_len;
#if defined(_WIN32)
    HANDLE thread;
#else
    pthread_t thread;
#endif
} jt_mock_upstream_t;

static int jt_mock_write_all(janus_io_t *io, const char *data, size_t length) {
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(io, data + offset, length - offset, &written);

        if (result != 0 || written == 0) {
            return -1;
        }
        offset += written;
    }
    return 0;
}

#if defined(_WIN32)
static DWORD WINAPI jt_mock_upstream_thread(LPVOID argument)
#else
static void *jt_mock_upstream_thread(void *argument)
#endif
{
    jt_mock_upstream_t *mock = (jt_mock_upstream_t *)argument;
    unsigned char scratch[4096];
    static const char default_response[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\nupstream ok";
    const char *response = mock->response != NULL ? mock->response : default_response;
    size_t response_len =
        mock->response != NULL ? mock->response_len : sizeof(default_response) - 1u;
    int total_connections = mock->connections > 0 ? mock->connections : 1;
    int per_connection = mock->requests_per_connection > 0 ? mock->requests_per_connection : 1;
    int connection_index;

    for (connection_index = 0; connection_index < total_connections; connection_index++) {
        janus_socket_t accepted = JANUS_INVALID_SOCKET;
        char peer[64];
        size_t bytes_read = 0;
        janus_io_t io;
        int request_index;

        if (janus_net_accept(mock->listener, &accepted, peer, sizeof(peer), NULL) != 0) {
            break;
        }
        mock->connections_served++;
        if (total_connections == 1) {
            janus_net_close(mock->listener);
            mock->listener = JANUS_INVALID_SOCKET;
        }
        (void)janus_net_set_recv_timeout(accepted, 5000);
        (void)janus_net_set_send_timeout(accepted, 5000);
        janus_io_init(&io, accepted);

        if (mock->close_first && connection_index == 0) {
            (void)janus_io_read(&io, scratch, sizeof(scratch), &bytes_read);
            janus_net_close(accepted);
            continue;
        }

        for (request_index = 0; request_index < per_connection; request_index++) {
            const char *current_response = response;
            size_t current_response_len = response_len;

            bytes_read = 0;
            if (janus_io_read(&io, scratch, sizeof(scratch), &bytes_read) != 0 || bytes_read == 0) {
                break;
            }
            if (mock->request_len + bytes_read <= sizeof(mock->request)) {
                memcpy(mock->request + mock->request_len, scratch, bytes_read);
                mock->request_len += bytes_read;
            }
            if (connection_index > 0 && mock->retry_response != NULL) {
                current_response = mock->retry_response;
                current_response_len = mock->retry_response_len;
            }
            if (jt_mock_write_all(&io, current_response, current_response_len) != 0) {
                break;
            }
            mock->requests_served++;
        }
        janus_net_close(accepted);
    }

#if defined(_WIN32)
    return 0;
#else
    return NULL;
#endif
}

static int jt_mock_upstream_start(jt_mock_upstream_t *mock) {
#if defined(_WIN32)
    mock->thread = CreateThread(NULL, 0, jt_mock_upstream_thread, mock, 0, NULL);
    return mock->thread != NULL ? 0 : -1;
#else
    return pthread_create(&mock->thread, NULL, jt_mock_upstream_thread, mock) == 0 ? 0 : -1;
#endif
}

static void jt_mock_upstream_join(jt_mock_upstream_t *mock) {
#if defined(_WIN32)
    if (mock->thread != NULL) {
        (void)WaitForSingleObject(mock->thread, INFINITE);
        (void)CloseHandle(mock->thread);
        mock->thread = NULL;
    }
#else
    (void)pthread_join(mock->thread, NULL);
#endif
}

int test_connection_reverse_proxy_success(void) {
    janus_http_proxy_shutdown();
    static const char request[] =
        "GET /api/x HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    static const char mock_response[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close, X-Hop\r\nX-Hop: secret\r\n"
        "\r\nupstream ok";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    jt_mock_upstream_t mock;
    janus_buffer_t response;
    char address[64];
    uint16_t upstream_port = 0;

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.response = mock_response;
    mock.response_len = sizeof(mock_response) - 1u;
    mock.connections = 1;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
    JT_ASSERT(jt_connection_buffer_contains(&response, "upstream ok"));
    JT_ASSERT(!jt_connection_buffer_contains(&response, "X-Hop"));
    JT_ASSERT(!jt_connection_buffer_contains(&response, "secret"));
    janus_buffer_free(&response);

    jt_mock_upstream_join(&mock);
    janus_net_close(mock.listener);
    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

int test_connection_reverse_proxy_early_hints(void) {
    janus_http_proxy_shutdown();
    static const char request[] =
        "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    static const char mock_response[] =
        "HTTP/1.1 103 Early Hints\r\nLink: </style.css>; rel=preload\r\n\r\n"
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    jt_mock_upstream_t mock;
    janus_buffer_t response;
    char address[64];
    uint16_t upstream_port = 0;

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.response = mock_response;
    mock.response_len = sizeof(mock_response) - 1u;
    mock.connections = 1;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
    JT_ASSERT(jt_connection_buffer_contains(&response, "ok"));
    JT_ASSERT(!jt_connection_buffer_contains(&response, "103"));
    janus_buffer_free(&response);

    jt_mock_upstream_join(&mock);
    janus_net_close(mock.listener);
    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

int test_connection_reverse_proxy_chunked(void) {
    janus_http_proxy_shutdown();
    static const char request[] =
        "GET /api/chunked HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    static const char mock_response[] =
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close, X-Hop\r\n"
        "X-Hop: secret\r\n\r\n5\r\nhello\r\n0\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    jt_mock_upstream_t mock;
    janus_buffer_t response;
    char address[64];
    uint16_t upstream_port = 0;

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.response = mock_response;
    mock.response_len = sizeof(mock_response) - 1u;
    mock.connections = 1;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
    JT_ASSERT(jt_connection_buffer_contains(&response, "Transfer-Encoding: chunked\r\n"));
    JT_ASSERT(jt_connection_buffer_contains(&response, "5\r\nhello\r\n0\r\n\r\n"));
    JT_ASSERT(!jt_connection_buffer_contains(&response, "X-Hop"));
    janus_buffer_free(&response);

    jt_mock_upstream_join(&mock);
    janus_net_close(mock.listener);
    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

int test_connection_reverse_proxy_keep_alive(void) {
    janus_http_proxy_shutdown();
    static const char requests[] =
        "GET /one HTTP/1.1\r\nHost: example.com\r\n\r\n"
        "GET /two HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    jt_mock_upstream_t mock;
    janus_buffer_t response;
    char address[64];
    uint16_t upstream_port = 0;
    const unsigned char *data;
    size_t length;
    size_t index;
    size_t matches = 0;

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.connections = 2;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, requests), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    data = janus_buffer_const_data(&response);
    length = janus_buffer_length(&response);
    for (index = 0; index + 15u <= length; index++) {
        if (memcmp(data + index, "HTTP/1.1 200 OK", 15) == 0) {
            matches++;
            index += 14u;
        }
    }
    JT_ASSERT_EQ_U64(matches, 2);
    JT_ASSERT(jt_connection_buffer_contains(&response, "upstream ok"));
    janus_buffer_free(&response);

    jt_mock_upstream_join(&mock);
    janus_net_close(mock.listener);
    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    return 0;
}

int test_connection_reverse_proxy_pool(void) {
    janus_http_proxy_shutdown();
    static const char request[] =
        "GET /pool HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    static const char mock_response[] = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\nupstream ok";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_mock_upstream_t mock;
    char address[64];
    uint16_t upstream_port = 0;
    int iteration;

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.response = mock_response;
    mock.response_len = sizeof(mock_response) - 1u;
    mock.connections = 1;
    mock.requests_per_connection = 2;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(janus_net_init(), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
    upstream.max_fails = 3;
    upstream.fail_timeout_ms = 10000;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);

    for (iteration = 0; iteration < 2; iteration++) {
        jt_connection_pair_t pair;
        janus_buffer_t response;

        JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
        JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
        JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer,
                                                     NULL, NULL, &error),
                         0);
        (void)janus_net_shutdown_write(pair.server);
        JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
        JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
        JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
        JT_ASSERT(jt_connection_buffer_contains(&response, "upstream ok"));
        janus_buffer_free(&response);
        jt_connection_pair_close(&pair);
    }

    jt_mock_upstream_join(&mock);
    JT_ASSERT_EQ_I64(mock.connections_served, 1);
    JT_ASSERT_EQ_I64(mock.requests_served, 2);
    janus_net_close(mock.listener);
    janus_pool_destroy(pool);
    janus_http_proxy_shutdown();
    return 0;
}

int test_connection_reverse_proxy_retry(void) {
    janus_http_proxy_shutdown();
    static const char request[] =
        "GET /retry HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    static const char ok_response[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\nupstream ok";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_router_t *router;
    janus_error_t error;
    jt_connection_pair_t pair;
    jt_mock_upstream_t mock;
    janus_buffer_t response;
    char address[64];
    uint16_t upstream_port = 0;

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.retry_response = ok_response;
    mock.retry_response_len = sizeof(ok_response) - 1u;
    mock.connections = 2;
    mock.requests_per_connection = 1;
    mock.close_first = 1;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
    upstream.max_fails = 3;
    upstream.fail_timeout_ms = 10000;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    handler.as.reverse_proxy.retries = 1;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(jt_connection_write(&pair.client_io, request), 0);
    JT_ASSERT_EQ_I64(janus_http_connection_serve(&server, router, &pair.server_io, pair.peer, NULL,
                                                 NULL, &error),
                     0);

    (void)janus_net_shutdown_write(pair.server);
    JT_ASSERT_EQ_I64(janus_buffer_init(&response, 0), 0);
    JT_ASSERT_EQ_I64(jt_connection_read_all(&pair.client_io, &response), 0);
    JT_ASSERT(jt_connection_buffer_contains(&response, "HTTP/1.1 200 OK\r\n"));
    JT_ASSERT(jt_connection_buffer_contains(&response, "upstream ok"));
    janus_buffer_free(&response);

    jt_mock_upstream_join(&mock);
    JT_ASSERT_EQ_I64(mock.connections_served, 2);
    JT_ASSERT_EQ_I64(mock.requests_served, 1);
    janus_net_close(mock.listener);
    jt_connection_pair_close(&pair);
    janus_pool_destroy(pool);
    janus_http_proxy_shutdown();
    return 0;
}

int test_connection_reverse_proxy_health(void) {
    janus_http_proxy_shutdown();
    static const char health_response[] = "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_upstream_config_t upstream;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_error_t error;
    jt_mock_upstream_t mock;
    char address[64];
    uint16_t upstream_port = 0;

    JT_ASSERT_NOT_NULL(pool);
    janus_config_init(&config, pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.response = health_response;
    mock.response_len = sizeof(health_response) - 1u;
    mock.connections = 1;
    mock.requests_per_connection = 1;

    janus_error_clear(&error);
    JT_ASSERT_EQ_I64(janus_net_init(), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);

    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
    upstream.max_fails = 3;
    upstream.fail_timeout_ms = 10000;

    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy.upstreams = &upstream;
    handler.as.reverse_proxy.upstream_count = 1;
    handler.as.reverse_proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    handler.as.reverse_proxy.health_uri = "/health";
    handler.as.reverse_proxy.health_uri_len = 7;
    handler.as.reverse_proxy.health_interval_ms = 100;
    handler.as.reverse_proxy.health_timeout_ms = 500;
    memset(&route, 0, sizeof(route));
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;
    config.has_http = true;
    config.http.servers = &server;
    config.http.server_count = 1;

    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(janus_http_proxy_start_health(&config, NULL, &error), 0);
    janus_thread_sleep_ms(1000);
    janus_http_proxy_stop_health();
    jt_mock_upstream_join(&mock);
    JT_ASSERT(mock.requests_served >= 1);
    janus_net_close(mock.listener);
    janus_pool_destroy(pool);
    janus_http_proxy_shutdown();
    return 0;
}

int test_connection_proxy_h2(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_reverse_proxy_config_t proxy;
    janus_http_request_t request;
    jt_connection_pair_t pair;
    jt_mock_upstream_t mock;
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_h2_response_t h2_response;
    janus_http_headers_t request_trailers;
    janus_buffer_t output;
    janus_error_t error;
    char address[64];
    uint16_t upstream_port = 0;
    int status = 0;
    bool keep_alive = false;
    bool started = false;
    size_t offset = 0;
    size_t count = 0;
    size_t consumed = 0;
    bool saw_status = false;
    bool saw_body = false;

    static const char chunked_response[] = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                           "5\r\nhello\r\n0\r\nX-Trailer: yes\r\n\r\n";

    JT_ASSERT_NOT_NULL(pool);
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.connections = 1;
    mock.response = chunked_response;
    mock.response_len = sizeof(chunked_response) - 1u;
    JT_ASSERT_EQ_I64(jt_connection_pair_open(&pair), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);
    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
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
    request.body_mode = JANUS_HTTP_BODY_CONTENT_LENGTH;
    request.content_length = 4;
    janus_http_headers_init(&request_trailers, pool);
    JT_ASSERT_EQ_I64(janus_http_headers_add(&request_trailers, "X-Req", 5, "ok", 2), 0);

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&decoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 512), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_init(&h2_response, encoder, &output, 1, 16384), 0);
    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    JT_ASSERT_EQ_I64(janus_http_proxy_request_h2(&proxy, &request, (const unsigned char *)"body", 4,
                                                 &request_trailers, NULL, NULL, &h2_response,
                                                 &status, &keep_alive, &started, &error),
                     0);
    JT_ASSERT_EQ_I64(status, 200);
    JT_ASSERT(started);
    JT_ASSERT(keep_alive);

    while (offset + 9u <= janus_buffer_length(&output)) {
        janus_h2_frame_header_t header;
        const unsigned char *data = janus_buffer_const_data(&output);

        JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(
                             data + offset, janus_buffer_length(&output) - offset, 16384, &header),
                         0);
        JT_ASSERT(janus_buffer_length(&output) - offset >= (size_t)header.length + 9u);
        if (header.type == JANUS_H2_FRAME_HEADERS && !saw_status) {
            janus_h2_header_field_t fields[8];

            JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(decoder, data + offset + 9u,
                                                           header.length, fields, 8, &count,
                                                           &consumed, 65536),
                             0);
            JT_ASSERT_EQ_U64(fields[0].value_len, 3);
            JT_ASSERT(memcmp(fields[0].value, "200", 3) == 0);
            saw_status = true;
        } else if (header.type == JANUS_H2_FRAME_DATA) {
            if (header.length == 5) {
                JT_ASSERT(memcmp(data + offset + 9u, "hello", 5) == 0);
                saw_body = true;
            } else {
                JT_ASSERT_EQ_U64(header.length, 0);
                JT_ASSERT((header.flags & JANUS_H2_FLAG_END_STREAM) != 0);
            }
        } else if (header.type == JANUS_H2_FRAME_HEADERS &&
                   (header.flags & JANUS_H2_FLAG_END_STREAM) != 0) {
            janus_h2_header_field_t fields[4];

            JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(decoder, data + offset + 9u,
                                                           header.length, fields, 4, &count,
                                                           &consumed, 65536),
                             0);
            JT_ASSERT_EQ_U64(count, 1);
            JT_ASSERT_EQ_U64(fields[0].name_len, 9);
            JT_ASSERT(memcmp(fields[0].name, "x-trailer", 9) == 0);
        }
        offset += header.length + 9u;
    }
    JT_ASSERT(saw_status);
    JT_ASSERT(saw_body);

    jt_mock_upstream_join(&mock);
    JT_ASSERT(mock.request_len < sizeof(mock.request));
    mock.request[mock.request_len] = '\0';
    JT_ASSERT(strstr(mock.request, "Transfer-Encoding: chunked") != NULL);
    JT_ASSERT(strstr(mock.request, "4\r\nbody\r\n0\r\n") != NULL);
    JT_ASSERT(strstr(mock.request, "X-Req: ok\r\n") != NULL);
    janus_net_close(mock.listener);
    jt_connection_pair_close(&pair);
    janus_h2_response_destroy(&h2_response);
    janus_buffer_free(&output);
    janus_h2_hpack_context_destroy(decoder);
    janus_h2_hpack_context_destroy(encoder);
    janus_pool_destroy(pool);
    return 0;
}

typedef struct jt_connection_h2c_server {
    janus_socket_t listener;
    const janus_router_t *router;
    int result;
} jt_connection_h2c_server_t;

static int jt_connection_h2c_server_main(void *argument) {
    jt_connection_h2c_server_t *server = (jt_connection_h2c_server_t *)argument;
    janus_socket_t fd = JANUS_INVALID_SOCKET;
    janus_error_t error;
    janus_io_t io;
    char peer[64];

    server->result = -1;
    if (janus_net_accept(server->listener, &fd, peer, sizeof(peer), &error) != 0) {
        return 0;
    }
    janus_io_init(&io, fd);
    server->result = janus_h2_serve(server->router, &io, "h2c", NULL, NULL, &error);
    janus_net_close(fd);
    return 0;
}

static bool jt_connection_contains(const janus_buffer_t *buffer, const char *needle,
                                   size_t needle_len) {
    const unsigned char *data = janus_buffer_const_data(buffer);
    size_t length = janus_buffer_length(buffer);
    size_t index;

    if (needle_len > length) {
        return false;
    }
    for (index = 0; index + needle_len <= length; index++) {
        if (memcmp(data + index, needle, needle_len) == 0) {
            return true;
        }
    }
    return false;
}

int test_connection_proxy_h2c(void) {
    const char *paths[] = {"/"};
    janus_match_set_t match;
    janus_respond_config_t respond;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server_config;
    jt_connection_h2c_server_t server;
    janus_pool_t *pool = janus_pool_create(0);
    janus_router_t *router = NULL;
    janus_upstream_config_t upstream;
    janus_reverse_proxy_config_t proxy;
    janus_http_request_t request;
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_response_t h2_response;
    janus_buffer_t output;
    janus_error_t error;
    janus_thread_t thread;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    uint16_t upstream_port = 0;
    char address[64];
    int status = 0;
    bool keep_alive = false;
    bool started = false;
    bool thread_started = false;
    bool output_initialized = false;
    bool response_initialized = false;
    int result = 1;

#define JT_H2C_CHECK(condition)                                                                    \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2C proxy check failed: %s\n", __FILE__, __LINE__,     \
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
    respond.body = "h2c-upstream";
    respond.body_len = 12;
    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond = respond;
    route.matches = &match;
    route.match_count = 1;
    route.handlers = &handler;
    route.handler_count = 1;
    server_config.routes = &route;
    server_config.route_count = 1;

    JT_H2C_CHECK(pool != NULL);
    router = janus_router_create(pool, &server_config, &error);
    JT_H2C_CHECK(router != NULL);
    JT_H2C_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2C_CHECK(janus_net_local_port(listener, &upstream_port, &error) == 0);
    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
    upstream.h2c = true;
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

    JT_H2C_CHECK(janus_h2_hpack_context_init(&encoder, 4096) == 0);
    JT_H2C_CHECK(janus_buffer_init(&output, 512) == 0);
    output_initialized = true;
    JT_H2C_CHECK(janus_h2_response_init(&h2_response, encoder, &output, 1, 16384) == 0);
    response_initialized = true;
    server.listener = listener;
    server.router = router;
    JT_H2C_CHECK(janus_thread_create(&thread, jt_connection_h2c_server_main, &server) == 0);
    thread_started = true;
    JT_H2C_CHECK(janus_http_proxy_request_h2(&proxy, &request, NULL, 0, NULL, NULL, NULL,
                                             &h2_response, &status, &keep_alive, &started,
                                             &error) == 0);
    JT_H2C_CHECK(status == 200);
    JT_H2C_CHECK(started);
    JT_H2C_CHECK(jt_connection_contains(&output, "h2c-upstream", 12));
    result = 0;

cleanup:
    if (thread_started) {
        janus_net_close(listener);
        listener = JANUS_INVALID_SOCKET;
        (void)janus_thread_join(&thread);
        if (server.result != 0) {
            result = 1;
        }
    }
    if (response_initialized) {
        janus_h2_response_destroy(&h2_response);
    }
    if (output_initialized) {
        janus_buffer_free(&output);
    }
    if (encoder != NULL) {
        janus_h2_hpack_context_destroy(encoder);
    }
    if (router != NULL) {
        janus_router_destroy(router);
    }
    if (pool != NULL) {
        janus_pool_destroy(pool);
    }
    janus_net_close(listener);
#undef JT_H2C_CHECK
    return result;
}

int test_connection_proxy_h2c_async(void) {
    const char *paths[] = {"/"};
    janus_match_set_t match;
    janus_respond_config_t respond;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server_config;
    jt_connection_h2c_server_t server;
    janus_pool_t *pool = janus_pool_create(0);
    janus_router_t *router = NULL;
    janus_upstream_config_t upstream;
    janus_reverse_proxy_config_t proxy;
    janus_http_request_t request;
    janus_proxy_async_t *async = NULL;
    janus_proxy_async_response_t response;
    janus_error_t error;
    janus_thread_t thread;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    uint16_t upstream_port = 0;
    char address[64];
    unsigned char body[32];
    size_t body_total = 0;
    bool body_done = false;
    bool thread_started = false;
    int result = 1;

#define JT_H2C_ASYNC_CHECK(condition)                                                              \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: H2C async proxy check failed: %s\n", __FILE__,         \
                          __LINE__, #condition);                                                   \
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
    respond.body = "h2c-upstream";
    respond.body_len = 12;
    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond = respond;
    route.matches = &match;
    route.match_count = 1;
    route.handlers = &handler;
    route.handler_count = 1;
    server_config.routes = &route;
    server_config.route_count = 1;

    JT_H2C_ASYNC_CHECK(pool != NULL);
    router = janus_router_create(pool, &server_config, &error);
    JT_H2C_ASYNC_CHECK(router != NULL);
    JT_H2C_ASYNC_CHECK(janus_net_listen("127.0.0.1", 0, 4, &listener, &error) == 0);
    JT_H2C_ASYNC_CHECK(janus_net_local_port(listener, &upstream_port, &error) == 0);
    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
    upstream.h2c = true;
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

    server.listener = listener;
    server.router = router;
    JT_H2C_ASYNC_CHECK(janus_thread_create(&thread, jt_connection_h2c_server_main, &server) == 0);
    thread_started = true;
    janus_http_proxy_shutdown();
    async =
        janus_proxy_async_create(&proxy, &request, NULL, 0, NULL, NULL, false, pool, NULL, &error);
    JT_H2C_ASYNC_CHECK(async != NULL);
    for (int iteration = 0; iteration < 200 && !janus_proxy_async_headers_ready(async);
         iteration++) {
        janus_poll_entry_t entry = {0};

        entry.fd = janus_proxy_async_fd(async);
        entry.want_read = janus_proxy_async_want_read(async);
        entry.want_write = janus_proxy_async_want_write(async);
        JT_H2C_ASYNC_CHECK(entry.want_read || entry.want_write);
        JT_H2C_ASYNC_CHECK(janus_poll_wait(&entry, 1, 1000, &error) > 0);
        JT_H2C_ASYNC_CHECK(janus_proxy_async_step(async, entry.readable, entry.writable, &error) ==
                           0);
    }
    JT_H2C_ASYNC_CHECK(janus_proxy_async_headers_ready(async));
    JT_H2C_ASYNC_CHECK(janus_proxy_async_response(async, &response));
    JT_H2C_ASYNC_CHECK(response.status == 200);
    for (int iteration = 0; iteration < 200 && !body_done; iteration++) {
        size_t produced = 0;

        JT_H2C_ASYNC_CHECK(janus_proxy_async_read_body(async, body + body_total,
                                                       sizeof(body) - body_total, &produced,
                                                       &body_done, &error) == 0);
        body_total += produced;
        if (body_done || janus_proxy_async_has_buffered(async)) {
            continue;
        }
        {
            janus_poll_entry_t entry = {0};

            entry.fd = janus_proxy_async_fd(async);
            entry.want_read = janus_proxy_async_want_read(async);
            entry.want_write = janus_proxy_async_want_write(async);
            JT_H2C_ASYNC_CHECK(entry.want_read || entry.want_write);
            JT_H2C_ASYNC_CHECK(janus_poll_wait(&entry, 1, 1000, &error) > 0);
            JT_H2C_ASYNC_CHECK(
                janus_proxy_async_step(async, entry.readable, entry.writable, &error) == 0);
        }
    }
    JT_H2C_ASYNC_CHECK(body_done);
    JT_H2C_ASYNC_CHECK(body_total == 12);
    JT_H2C_ASYNC_CHECK(memcmp(body, "h2c-upstream", 12) == 0);
    result = 0;

cleanup:
    if (async != NULL) {
        janus_proxy_async_destroy(async);
    }
    janus_http_proxy_shutdown();
    if (thread_started) {
        janus_net_close(listener);
        listener = JANUS_INVALID_SOCKET;
        (void)janus_thread_join(&thread);
        if (server.result != 0) {
            result = 1;
        }
    }
    if (router != NULL) {
        janus_router_destroy(router);
    }
    if (pool != NULL) {
        janus_pool_destroy(pool);
    }
    janus_net_close(listener);
#undef JT_H2C_ASYNC_CHECK
    return result;
}

int test_connection_proxy_async(void) {
    static const char mock_response[] =
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nX-Async: yes\r\n\r\nok";
    janus_pool_t *pool = janus_pool_create(0);
    janus_upstream_config_t upstream;
    janus_reverse_proxy_config_t proxy;
    janus_http_request_t request;
    janus_proxy_async_t *async;
    janus_proxy_async_response_t response;
    jt_mock_upstream_t mock;
    janus_error_t error;
    char address[64];
    uint16_t upstream_port = 0;
    unsigned char body_buffer[8];
    size_t body_total = 0;
    bool body_done = false;
    int result = 1;

    JT_ASSERT_NOT_NULL(pool);
    janus_http_proxy_shutdown();
    memset(&mock, 0, sizeof(mock));
    mock.listener = JANUS_INVALID_SOCKET;
    mock.connections = 1;
    mock.response = mock_response;
    mock.response_len = sizeof(mock_response) - 1u;
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &mock.listener, &error), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(mock.listener, &upstream_port, &error), 0);
    (void)snprintf(address, sizeof(address), "127.0.0.1:%u", (unsigned int)upstream_port);
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = address;
    upstream.address_len = strlen(address);
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = upstream_port;
    upstream.weight = 1;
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

    JT_ASSERT_EQ_I64(jt_mock_upstream_start(&mock), 0);
    async =
        janus_proxy_async_create(&proxy, &request, NULL, 0, NULL, NULL, false, pool, NULL, &error);
    JT_ASSERT_NOT_NULL(async);
    for (int iteration = 0; iteration < 100; iteration++) {
        janus_poll_entry_t entry;
        int polled;

        if (janus_proxy_async_headers_ready(async)) {
            break;
        }
        entry = (janus_poll_entry_t){0};
        entry.fd = janus_proxy_async_fd(async);
        entry.want_read = janus_proxy_async_want_read(async);
        entry.want_write = janus_proxy_async_want_write(async);
        JT_ASSERT(entry.want_read || entry.want_write);
        polled = janus_poll_wait(&entry, 1, 1000, &error);
        JT_ASSERT(polled > 0);
        JT_ASSERT_EQ_I64(janus_proxy_async_step(async, entry.readable, entry.writable, &error), 0);
    }
    JT_ASSERT(janus_proxy_async_headers_ready(async));
    JT_ASSERT(janus_proxy_async_response(async, &response));
    JT_ASSERT_EQ_I64(response.status, 200);
    JT_ASSERT(response.has_content_length);
    JT_ASSERT_EQ_U64(response.content_length, 2);
    for (int iteration = 0; iteration < 100 && !body_done; iteration++) {
        size_t produced = 0;

        JT_ASSERT_EQ_I64(janus_proxy_async_read_body(async, body_buffer + body_total,
                                                     sizeof(body_buffer) - body_total, &produced,
                                                     &body_done, &error),
                         0);
        body_total += produced;
        if (body_done || janus_proxy_async_has_buffered(async)) {
            continue;
        }
        {
            janus_poll_entry_t entry = {0};
            int polled;

            entry.fd = janus_proxy_async_fd(async);
            entry.want_read = janus_proxy_async_want_read(async);
            entry.want_write = janus_proxy_async_want_write(async);
            JT_ASSERT(entry.want_read || entry.want_write);
            polled = janus_poll_wait(&entry, 1, 1000, &error);
            JT_ASSERT(polled > 0);
            JT_ASSERT_EQ_I64(janus_proxy_async_step(async, entry.readable, entry.writable, &error),
                             0);
        }
    }
    JT_ASSERT(body_done);
    JT_ASSERT_EQ_U64(body_total, 2);
    JT_ASSERT_MEM_EQ(body_buffer, "ok", 2);
    result = 0;

    janus_proxy_async_destroy(async);
    jt_mock_upstream_join(&mock);
    janus_net_close(mock.listener);
    janus_pool_destroy(pool);
    janus_http_proxy_shutdown();
    return result;
}
