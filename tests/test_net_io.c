#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/platform/io.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"
#include "janus/platform/thread.h"

int test_net_listen_connect(void) {
    janus_error_t err;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server = JANUS_INVALID_SOCKET;
    janus_io_t client_io;
    janus_io_t server_io;
    char peer[64];
    char buffer[16];
    uint16_t port = 0;
    size_t transferred = 0;
    size_t received = 0;
    uint32_t timeout_ms = 0;

    janus_error_clear(&err);
    JT_ASSERT_EQ_I64(janus_net_init(), 0);

    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &listener, &err), 0);
    JT_ASSERT(janus_net_is_valid(listener));
    JT_ASSERT_EQ_I64(janus_net_local_port(listener, &port, &err), 0);
    JT_ASSERT(port != 0);

    JT_ASSERT_EQ_I64(janus_net_connect("127.0.0.1", port, false, &client, &err), 0);
    JT_ASSERT(janus_net_is_valid(client));

    peer[0] = '\0';
    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);
    JT_ASSERT(janus_net_is_valid(server));
    JT_ASSERT(peer[0] != '\0');

    JT_ASSERT_EQ_I64(janus_net_set_nodelay(client, true), 0);
    JT_ASSERT_EQ_I64(janus_net_set_keepalive(client, true), 0);
    JT_ASSERT_EQ_I64(janus_net_set_nonblocking(server, true), 0);
    JT_ASSERT_EQ_I64(janus_net_set_nonblocking(server, false), 0);
    JT_ASSERT_EQ_I64(janus_net_set_recv_timeout(client, 1500), 0);
    JT_ASSERT_EQ_I64(janus_net_get_recv_timeout(client, &timeout_ms), 0);
    JT_ASSERT_EQ_U64(timeout_ms, 1500);

    janus_io_init(&client_io, client);
    janus_io_init(&server_io, server);

    JT_ASSERT_EQ_I64(janus_io_write(&client_io, "ping", 4, &transferred), 0);
    JT_ASSERT_EQ_U64(transferred, 4);

    JT_ASSERT_EQ_I64(janus_io_read(&server_io, buffer, sizeof(buffer), &received), 0);
    JT_ASSERT_EQ_U64(received, 4);
    JT_ASSERT_MEM_EQ(buffer, "ping", 4);

    JT_ASSERT_EQ_I64(janus_io_write(&server_io, "pong", 4, &transferred), 0);
    JT_ASSERT_EQ_U64(transferred, 4);

    JT_ASSERT_EQ_I64(janus_io_read(&client_io, buffer, sizeof(buffer), &received), 0);
    JT_ASSERT_EQ_U64(received, 4);
    JT_ASSERT_MEM_EQ(buffer, "pong", 4);

    JT_ASSERT_EQ_I64(janus_io_shutdown_write(&client_io), 0);
    JT_ASSERT_EQ_I64(janus_io_read(&server_io, buffer, sizeof(buffer), &received), 0);
    JT_ASSERT_EQ_U64(received, 0);

    janus_net_close(client);
    janus_net_close(server);
    janus_net_close(listener);
    janus_net_shutdown();
    return 0;
}

int test_poll_read_write(void) {
    janus_error_t err;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server = JANUS_INVALID_SOCKET;
    janus_poll_entry_t entry;
    janus_io_t client_io;
    char peer[64];
    uint16_t port = 0;
    size_t transferred = 0;

    janus_error_clear(&err);
    JT_ASSERT_EQ_I64(janus_net_init(), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &listener, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(listener, &port, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_connect("127.0.0.1", port, false, &client, &err), 0);

    entry = (janus_poll_entry_t){0};
    entry.fd = listener;
    entry.want_read = true;
    JT_ASSERT(janus_poll_wait(&entry, 1, 1000, &err) >= 1);
    JT_ASSERT(entry.readable);

    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);
    entry = (janus_poll_entry_t){0};
    entry.fd = client;
    entry.want_write = true;
    JT_ASSERT(janus_poll_wait(&entry, 1, 1000, &err) >= 1);
    JT_ASSERT(entry.writable);

    entry = (janus_poll_entry_t){0};
    entry.fd = server;
    entry.want_read = true;
    JT_ASSERT_EQ_I64(janus_poll_wait(&entry, 1, 0, &err), 0);
    JT_ASSERT(!entry.readable);

    janus_io_init(&client_io, client);
    JT_ASSERT_EQ_I64(janus_io_write(&client_io, "x", 1, &transferred), 0);
    JT_ASSERT_EQ_U64(transferred, 1);
    entry = (janus_poll_entry_t){0};
    entry.fd = server;
    entry.want_read = true;
    JT_ASSERT(janus_poll_wait(&entry, 1, 1000, &err) >= 1);
    JT_ASSERT(entry.readable);

    janus_net_close(client);
    janus_net_close(server);
    janus_net_close(listener);
    janus_net_shutdown();
    return 0;
}

int test_net_connect_finish(void) {
    janus_error_t err;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server = JANUS_INVALID_SOCKET;
    janus_poll_entry_t entry;
    char peer[64];
    uint16_t port = 0;
    int result;

    janus_error_clear(&err);
    JT_ASSERT_EQ_I64(janus_net_init(), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &listener, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(listener, &port, &err), 0);
    result = janus_net_connect("127.0.0.1", port, true, &client, &err);
    JT_ASSERT(result == 0 || result == -EINPROGRESS);
    if (result == -EINPROGRESS) {
        entry = (janus_poll_entry_t){0};
        entry.fd = client;
        entry.want_write = true;
        JT_ASSERT(janus_poll_wait(&entry, 1, 1000, &err) >= 1);
        JT_ASSERT(entry.writable);
    }
    JT_ASSERT_EQ_I64(janus_net_connect_finish(client, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);

    janus_net_close(client);
    janus_net_close(server);
    janus_net_close(listener);
    janus_net_shutdown();
    return 0;
}

int test_dns_cache(void) {
    janus_error_t err;
    janus_socket_t listener = JANUS_INVALID_SOCKET;
    janus_socket_t client = JANUS_INVALID_SOCKET;
    janus_socket_t server = JANUS_INVALID_SOCKET;
    char peer[64];
    uint16_t port = 0;
    uint64_t hits = 0;
    uint64_t misses = 0;

    janus_error_clear(&err);
    JT_ASSERT_EQ_I64(janus_net_init(), 0);
    JT_ASSERT_EQ_I64(janus_net_listen("127.0.0.1", 0, 4, &listener, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_local_port(listener, &port, &err), 0);

    janus_net_dns_cache_flush();
    janus_net_dns_cache_set_ttl_ms(60000);
    JT_ASSERT_EQ_I64(janus_net_connect("127.0.0.1", port, false, &client, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);
    janus_net_close(client);
    janus_net_close(server);
    client = JANUS_INVALID_SOCKET;
    server = JANUS_INVALID_SOCKET;

    JT_ASSERT_EQ_I64(janus_net_connect("127.0.0.1", port, false, &client, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);
    janus_net_close(client);
    janus_net_close(server);
    client = JANUS_INVALID_SOCKET;
    server = JANUS_INVALID_SOCKET;

    janus_net_dns_cache_stats(&hits, &misses);
    JT_ASSERT_EQ_U64(misses, 1);
    JT_ASSERT_EQ_U64(hits, 1);

    janus_net_dns_cache_flush();
    janus_net_dns_cache_set_ttl_ms(1);
    JT_ASSERT_EQ_I64(janus_net_connect("127.0.0.1", port, false, &client, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);
    janus_net_close(client);
    janus_net_close(server);
    client = JANUS_INVALID_SOCKET;
    server = JANUS_INVALID_SOCKET;
    janus_thread_sleep_ms(10);
    JT_ASSERT_EQ_I64(janus_net_connect("127.0.0.1", port, false, &client, &err), 0);
    JT_ASSERT_EQ_I64(janus_net_accept(listener, &server, peer, sizeof(peer), &err), 0);
    janus_net_close(client);
    janus_net_close(server);

    janus_net_dns_cache_stats(&hits, &misses);
    JT_ASSERT_EQ_U64(misses, 2);
    JT_ASSERT_EQ_U64(hits, 0);

    janus_net_dns_cache_flush();
    janus_net_dns_cache_stats(&hits, &misses);
    JT_ASSERT_EQ_U64(misses, 0);
    JT_ASSERT_EQ_U64(hits, 0);
    janus_net_dns_cache_set_ttl_ms(60000);

    janus_net_close(listener);
    janus_net_shutdown();
    return 0;
}
