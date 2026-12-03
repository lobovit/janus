/*
 * net.h - Portable non-blocking socket primitives.
 *
 * The socket type is intentionally opaque: int on POSIX and an integer
 * handle on Windows. Every failure returns a negative errno and records
 * detailed context in janus_error_t.
 */
#ifndef JANUS_PLATFORM_NET_H
#define JANUS_PLATFORM_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/error.h"

#if defined(_WIN32)
typedef uintptr_t janus_socket_t;
#define JANUS_INVALID_SOCKET ((janus_socket_t)(~(uintptr_t)0))
#else
typedef int janus_socket_t;
#define JANUS_INVALID_SOCKET (-1)
#endif

/**
 * janus_net_init - Initialize the networking subsystem.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_net_init(void);

/**
 * janus_net_shutdown - Release networking subsystem state.
 */
void janus_net_shutdown(void);

/**
 * janus_net_last_error - Read the pending socket error as negative errno.
 */
int janus_net_last_error(void);

bool janus_net_is_valid(janus_socket_t fd);
void janus_net_close(janus_socket_t fd);

int janus_net_set_nonblocking(janus_socket_t fd, bool enabled);
int janus_net_set_reuseaddr(janus_socket_t fd, bool enabled);
int janus_net_set_reuseport(janus_socket_t fd, bool enabled);
int janus_net_set_nodelay(janus_socket_t fd, bool enabled);
int janus_net_set_keepalive(janus_socket_t fd, bool enabled);
int janus_net_set_close_on_exec(janus_socket_t fd, bool enabled);

/**
 * janus_net_set_recv_timeout - Set the socket receive timeout.
 * @fd: socket.
 * @milliseconds: timeout; 0 disables it.
 */
int janus_net_set_recv_timeout(janus_socket_t fd, uint32_t milliseconds);
int janus_net_set_send_timeout(janus_socket_t fd, uint32_t milliseconds);
int janus_net_get_recv_timeout(janus_socket_t fd, uint32_t *milliseconds);

/**
 * janus_net_listen - Bind and listen on @host:@port.
 * @host: numeric host or name; NULL binds the wildcard address.
 * @port: TCP port; 0 asks the kernel for an ephemeral port.
 * @backlog: listen backlog; values <= 0 select a safe default.
 * @out_socket: receives the listening socket.
 * @err: optional error context.
 *
 * The returned socket is blocking; call janus_net_set_nonblocking when the
 * event loop takes ownership.
 *
 * Return: 0 on success, negative errno on failure.
 */
int janus_net_listen(const char *host, uint16_t port, int backlog, janus_socket_t *out_socket,
                     janus_error_t *err);

/**
 * janus_net_accept - Accept a connection.
 * @listener: listening socket.
 * @out_socket: receives the accepted socket.
 * @peer: optional buffer for the numeric peer address.
 * @peer_cap: capacity of @peer.
 * @err: optional error context.
 *
 * Return: 0 on success, -EAGAIN when no connection is pending, or another
 * negative errno on failure.
 */
int janus_net_accept(janus_socket_t listener, janus_socket_t *out_socket, char *peer,
                     size_t peer_cap, janus_error_t *err);

/**
 * janus_net_connect - Connect to @host:@port.
 * @host: destination host.
 * @port: destination port.
 * @nonblocking: request a non-blocking connect.
 * @out_socket: receives the connected socket.
 * @err: optional error context.
 *
 * Return: 0 on success, -EINPROGRESS when a non-blocking connect is in
 * progress, or another negative errno on failure.
 */
int janus_net_connect(const char *host, uint16_t port, bool nonblocking, janus_socket_t *out_socket,
                      janus_error_t *err);

/**
 * janus_net_wait_connected - Finish a non-blocking connect with a timeout.
 * @fd: socket returned by janus_net_connect with -EINPROGRESS.
 * @timeout_ms: maximum wait in milliseconds.
 * @err: optional error context.
 *
 * Return: 0 when connected, -ETIMEDOUT on timeout, or another negative errno.
 */
int janus_net_wait_connected(janus_socket_t fd, uint32_t timeout_ms, janus_error_t *err);

/**
 * janus_net_connect_finish - Check a non-blocking connect after readiness.
 * @fd: socket returned by janus_net_connect with -EINPROGRESS.
 * @err: optional error context.
 *
 * Return: 0 when connected, or a negative errno from SO_ERROR.
 */
int janus_net_connect_finish(janus_socket_t fd, janus_error_t *err);

/**
 * janus_net_local_port - Read the local port bound to @fd.
 */
int janus_net_local_port(janus_socket_t fd, uint16_t *out_port, janus_error_t *err);

/**
 * janus_net_shutdown_write - Half-close the write side of a connection.
 */
int janus_net_shutdown_write(janus_socket_t fd);

/**
 * janus_net_idle_connection_usable - Check an idle connection before reuse.
 *
 * A safe keep-alive connection has no pending bytes and has not been closed
 * by the peer. Readable data here means either EOF or protocol desync, so the
 * caller must discard the connection.
 */
bool janus_net_idle_connection_usable(janus_socket_t fd);

/**
 * DNS result cache. Janus keeps resolved host:port lists for a short TTL so
 * repeated upstream connects do not call getaddrinfo every time. The first
 * lookup still blocks in getaddrinfo.
 */
void janus_net_dns_cache_flush(void);
void janus_net_dns_cache_set_ttl_ms(uint32_t ttl_ms);
void janus_net_dns_cache_stats(uint64_t *hits, uint64_t *misses);

#endif /* JANUS_PLATFORM_NET_H */
