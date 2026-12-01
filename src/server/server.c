#include "janus/server/server.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "janus/http/connection.h"
#include "janus/http/proxy.h"
#include "janus/http/router.h"
#include "janus/platform/net.h"
#include "janus/platform/thread.h"
#include "janus/platform/tls.h"

#if defined(_WIN32)
#include <windows.h>
#include <winsock2.h>
#else
#include <poll.h>
#endif

typedef struct janus_server_listener {
    janus_socket_t fd;
    const janus_server_config_t *server;
    janus_router_t *router;
    janus_tls_context_t *tls;
} janus_server_listener_t;

typedef struct janus_server_poll_entry {
    janus_socket_t fd;
    bool readable;
} janus_server_poll_entry_t;

static volatile sig_atomic_t janus_server_stop_requested;
static volatile sig_atomic_t janus_server_reload_requested;

static void janus_server_signal_handler(int signal_number) {
    (void)signal_number;
    janus_server_stop_requested = 1;
}

#if defined(SIGHUP)
static void janus_server_reload_handler(int signal_number) {
    (void)signal_number;
    janus_server_reload_requested = 1;
}
#endif

static void janus_server_install_signals(void) {
    (void)signal(SIGINT, janus_server_signal_handler);
    (void)signal(SIGTERM, janus_server_signal_handler);
#if defined(SIGHUP)
    (void)signal(SIGHUP, janus_server_reload_handler);
#endif
}

static bool janus_server_should_stop(void) {
    return janus_server_stop_requested != 0 || janus_server_reload_requested != 0;
}

static int janus_server_parse_listen(janus_pool_t *pool, const char *address, char **host_out,
                                     uint16_t *port_out, janus_error_t *error) {
    const char *colon;
    const char *host_start = NULL;
    size_t host_len = 0;
    uint32_t port = 0;
    const char *cursor;
    char *host;

    if (address == NULL || address[0] == '\0') {
        JANUS_ERROR_SET(error, -EINVAL, "empty listen address");
        return -EINVAL;
    }

    if (address[0] == ':') {
        colon = address;
    } else if (address[0] == '[') {
        const char *closing = strchr(address, ']');

        if (closing == NULL || closing[1] != ':') {
            JANUS_ERROR_SET(error, -EINVAL, "invalid IPv6 listen address '%s'", address);
            return -EINVAL;
        }
        host_start = address + 1;
        host_len = (size_t)(closing - address) - 1u;
        colon = closing + 1;
    } else {
        colon = strrchr(address, ':');
        if (colon == NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "listen address '%s' requires a port", address);
            return -EINVAL;
        }
        host_start = address;
        host_len = (size_t)(colon - address);
        if (host_len == 0) {
            host_start = NULL;
        }
    }

    cursor = colon + 1;
    if (*cursor == '\0') {
        JANUS_ERROR_SET(error, -EINVAL, "missing port in '%s'", address);
        return -EINVAL;
    }
    while (*cursor != '\0') {
        unsigned char byte = (unsigned char)*cursor;

        if (byte < '0' || byte > '9') {
            JANUS_ERROR_SET(error, -EINVAL, "invalid port in '%s'", address);
            return -EINVAL;
        }
        port = (port * 10u) + (uint32_t)(byte - '0');
        if (port > 65535u) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid port in '%s'", address);
            return -EINVAL;
        }
        cursor++;
    }
    if (port == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid port in '%s'", address);
        return -EINVAL;
    }

    if (host_start != NULL) {
        host = (char *)janus_pool_alloc(pool, host_len + 1u);
        if (host == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory parsing listen address");
            return -ENOMEM;
        }
        memcpy(host, host_start, host_len);
        host[host_len] = '\0';
        *host_out = host;
    } else {
        *host_out = NULL;
    }
    *port_out = (uint16_t)port;
    return 0;
}

static int janus_server_poll(janus_server_poll_entry_t *entries, size_t count, int timeout_ms,
                             janus_error_t *error) {
    size_t index;

    if (count == 0) {
        return 0;
    }

#if defined(_WIN32)
    WSAPOLLFD *poll_fds;

    poll_fds = (WSAPOLLFD *)malloc(count * sizeof(*poll_fds));
    if (poll_fds == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory polling listeners");
        return -ENOMEM;
    }
    for (index = 0; index < count; index++) {
        poll_fds[index].fd = (SOCKET)entries[index].fd;
        poll_fds[index].events = POLLRDNORM;
        poll_fds[index].revents = 0;
        entries[index].readable = false;
    }
    {
        int result = WSAPoll(poll_fds, (ULONG)count, timeout_ms);

        if (result == SOCKET_ERROR) {
            int saved = WSAGetLastError();

            free(poll_fds);
            if (saved == WSAEINTR) {
                return 0;
            }
            JANUS_ERROR_SET(error, -EIO, "poll failed (WSA error %d)", saved);
            return -EIO;
        }
        for (index = 0; index < count; index++) {
            entries[index].readable =
                (poll_fds[index].revents & (POLLRDNORM | POLLERR | POLLHUP)) != 0;
        }
        free(poll_fds);
        return result;
    }
#else
    struct pollfd *poll_fds;
    int result;

    poll_fds = (struct pollfd *)malloc(count * sizeof(*poll_fds));
    if (poll_fds == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory polling listeners");
        return -ENOMEM;
    }
    for (index = 0; index < count; index++) {
        poll_fds[index].fd = entries[index].fd;
        poll_fds[index].events = POLLIN;
        poll_fds[index].revents = 0;
        entries[index].readable = false;
    }
    result = poll(poll_fds, (nfds_t)count, timeout_ms);
    if (result < 0) {
        int saved = errno;

        free(poll_fds);
        if (saved == EINTR) {
            return 0;
        }
        JANUS_ERROR_SET(error, -saved, "poll failed: %s", strerror(saved));
        return -saved;
    }
    for (index = 0; index < count; index++) {
        entries[index].readable = (poll_fds[index].revents & (POLLIN | POLLERR | POLLHUP)) != 0;
    }
    free(poll_fds);
    return result;
#endif
}

static void janus_server_close_listeners(janus_server_listener_t *listeners, size_t count) {
    size_t index;

    for (index = 0; index < count; index++) {
        if (janus_net_is_valid(listeners[index].fd)) {
            janus_net_close(listeners[index].fd);
            listeners[index].fd = JANUS_INVALID_SOCKET;
        }
#if defined(JANUS_TLS)
        if (listeners[index].tls != NULL) {
            janus_tls_context_destroy(listeners[index].tls);
            listeners[index].tls = NULL;
        }
#endif
    }
}

typedef struct janus_server_worker {
    janus_server_listener_t *listeners;
    size_t listener_count;
    janus_server_poll_entry_t *poll_entries;
    janus_logger_t *logger;
    const janus_http_limits_t *limits;
    uint32_t poll_timeout_ms;
    uint32_t client_timeout_ms;
    int result;
} janus_server_worker_t;

static int janus_server_worker_main(void *argument) {
    janus_server_worker_t *worker = (janus_server_worker_t *)argument;

    while (!janus_server_should_stop()) {
        size_t index;
        int polled;
        janus_error_t poll_error;

        for (index = 0; index < worker->listener_count; index++) {
            worker->poll_entries[index].fd = worker->listeners[index].fd;
            worker->poll_entries[index].readable = false;
        }

        janus_error_clear(&poll_error);
        polled = janus_server_poll(worker->poll_entries, worker->listener_count,
                                   (int)worker->poll_timeout_ms, &poll_error);
        if (polled < 0) {
            worker->result = -1;
            janus_server_stop_requested = 1;
            if (worker->logger != NULL) {
                JANUS_LOG_ERROR(worker->logger, "server", "poll failed: %s", poll_error.message);
            }
            break;
        }
        if (janus_server_should_stop()) {
            break;
        }
        if (polled == 0) {
            continue;
        }

        for (index = 0; index < worker->listener_count && !janus_server_should_stop(); index++) {
            if (!worker->poll_entries[index].readable) {
                continue;
            }

            for (;;) {
                janus_socket_t client = JANUS_INVALID_SOCKET;
                char peer[64];
                janus_error_t accept_error;
                janus_error_t connection_error;
                janus_io_t io;
                int accept_result;

                janus_error_clear(&accept_error);
                accept_result = janus_net_accept(worker->listeners[index].fd, &client, peer,
                                                 sizeof(peer), &accept_error);
                if (accept_result == -EAGAIN) {
                    break;
                }
                if (accept_result != 0) {
                    if (worker->logger != NULL) {
                        if (accept_result == -EMFILE || accept_result == -ENFILE) {
                            JANUS_LOG_WARN(worker->logger, "server", "accept backlog exhausted");
                        } else {
                            JANUS_LOG_WARN(worker->logger, "server", "accept failed: %s",
                                           accept_error.message);
                        }
                    }
                    break;
                }

                (void)janus_net_set_nonblocking(client, false);
                (void)janus_net_set_nodelay(client, true);
                (void)janus_net_set_recv_timeout(client, worker->client_timeout_ms);
                (void)janus_net_set_send_timeout(client, worker->client_timeout_ms);

                janus_io_init(&io, client);
#if defined(JANUS_TLS)
                if (worker->listeners[index].tls != NULL) {
                    janus_tls_connection_t *tls_connection = NULL;

                    janus_error_clear(&connection_error);
                    if (janus_tls_accept(worker->listeners[index].tls, client, &tls_connection,
                                         &connection_error) != 0) {
                        if (worker->logger != NULL) {
                            JANUS_LOG_WARN(worker->logger, "tls", "handshake failed: %s",
                                           connection_error.message);
                        }
                        janus_net_close(client);
                        continue;
                    }
                    janus_io_set_tls(&io, tls_connection);
                }
#endif
                janus_error_clear(&connection_error);
                if (janus_http_connection_serve(
                        worker->listeners[index].server, worker->listeners[index].router, &io, peer,
                        worker->logger, worker->limits, &connection_error) != 0 &&
                    worker->logger != NULL) {
                    JANUS_LOG_WARN(worker->logger, "http", "connection error: %s",
                                   connection_error.message);
                }
                janus_io_tls_destroy(&io);
                janus_net_close(client);

                if (janus_server_should_stop()) {
                    break;
                }
            }
        }
    }

    return 0;
}

int janus_server_run(const janus_config_t *config, janus_logger_t *logger, janus_error_t *error) {
    size_t total_listeners = 0;
    size_t listener_index = 0;
    size_t server_index;
    janus_server_listener_t *listeners;
    janus_server_worker_t *workers = NULL;
    janus_thread_t *threads = NULL;
    size_t worker_count = 0;
    size_t worker_index;
    size_t created_workers = 0;
    int result = 0;

    if (config == NULL || config->pool == NULL || !config->has_http ||
        config->http.server_count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "configuration has no HTTP servers");
        return -EINVAL;
    }

    for (server_index = 0; server_index < config->http.server_count; server_index++) {
        if (config->http.servers[server_index].listen_count == 0) {
            JANUS_ERROR_SET(error, -EINVAL, "server has no listen addresses");
            return -EINVAL;
        }
        total_listeners += config->http.servers[server_index].listen_count;
    }

    listeners = (janus_server_listener_t *)janus_pool_calloc(config->pool, total_listeners,
                                                             sizeof(*listeners));
    if (listeners == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating listeners");
        return -ENOMEM;
    }

    if (janus_net_init() != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to initialize networking");
        return -EIO;
    }

    for (server_index = 0; server_index < config->http.server_count; server_index++) {
        const janus_server_config_t *server = &config->http.servers[server_index];
        janus_router_t *router;
        size_t listen_index;

        router = janus_router_create(config->pool, server, error);
        if (router == NULL) {
            janus_server_close_listeners(listeners, listener_index);
            janus_net_shutdown();
            return -1;
        }

        for (listen_index = 0; listen_index < server->listen_count; listen_index++) {
            char *host = NULL;
            uint16_t port = 0;
            janus_socket_t fd = JANUS_INVALID_SOCKET;
            janus_error_t local_error;

            if (janus_server_parse_listen(config->pool, server->listen[listen_index], &host, &port,
                                          error) != 0) {
                janus_server_close_listeners(listeners, listener_index);
                janus_net_shutdown();
                return -1;
            }

            janus_error_clear(&local_error);
            if (janus_net_listen(host, port, (int)config->proxy.backlog, &fd, &local_error) != 0) {
                JANUS_ERROR_SET(error, local_error.code, "failed to listen on %s: %s",
                                server->listen[listen_index], local_error.message);
                janus_server_close_listeners(listeners, listener_index);
                janus_net_shutdown();
                return local_error.code != 0 ? local_error.code : -EIO;
            }
            if (janus_net_set_nonblocking(fd, true) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to configure listener");
                janus_net_close(fd);
                janus_server_close_listeners(listeners, listener_index);
                janus_net_shutdown();
                return -EIO;
            }

            if (server->tls_enabled) {
#if defined(JANUS_TLS)
                janus_error_clear(&local_error);
                if (janus_tls_context_create(server->tls_cert, server->tls_key,
                                             &listeners[listener_index].tls, &local_error) != 0) {
                    JANUS_ERROR_SET(error, local_error.code, "failed to configure TLS: %s",
                                    local_error.message);
                    janus_net_close(fd);
                    janus_server_close_listeners(listeners, listener_index);
                    janus_net_shutdown();
                    return local_error.code != 0 ? local_error.code : -EIO;
                }
#else
                JANUS_ERROR_SET(error, -ENOTSUP, "TLS configuration requires a build with TLS=1");
                janus_net_close(fd);
                janus_server_close_listeners(listeners, listener_index);
                janus_net_shutdown();
                return -ENOTSUP;
#endif
            }

            listeners[listener_index].fd = fd;
            listeners[listener_index].server = server;
            listeners[listener_index].router = router;
            listener_index++;

            if (logger != NULL) {
                JANUS_LOG_INFO(logger, "server", "listening on %s%s",
                               server->tls_enabled ? "https://" : "", server->listen[listen_index]);
            }
        }
    }

    janus_server_stop_requested = 0;
    janus_server_reload_requested = 0;
    janus_server_install_signals();
    janus_http_proxy_set_runtime(config);

    {
        janus_error_t health_error;

        janus_error_clear(&health_error);
        if (janus_http_proxy_start_health(config, logger, &health_error) != 0 && logger != NULL) {
            JANUS_LOG_WARN(logger, "health", "failed to start active health checks: %s",
                           health_error.message);
        }
    }

    worker_count = config->workers;
    if (worker_count == 0) {
        unsigned int hardware = janus_thread_hardware_concurrency();

        worker_count = hardware > 0u ? (size_t)hardware : 1u;
    }
    if (worker_count > JANUS_MAX_WORKERS) {
        worker_count = JANUS_MAX_WORKERS;
    }
    if (worker_count < 1u) {
        worker_count = 1u;
    }

    workers =
        (janus_server_worker_t *)janus_pool_calloc(config->pool, worker_count, sizeof(*workers));
    threads = (janus_thread_t *)janus_pool_calloc(config->pool, worker_count, sizeof(*threads));
    if (workers == NULL || threads == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating server workers");
        janus_server_close_listeners(listeners, listener_index);
        janus_net_shutdown();
        return -ENOMEM;
    }

    for (worker_index = 0; worker_index < worker_count; worker_index++) {
        workers[worker_index].listeners = listeners;
        workers[worker_index].listener_count = listener_index;
        workers[worker_index].logger = logger;
        workers[worker_index].limits = &config->limits;
        workers[worker_index].poll_timeout_ms = config->timeouts.poll_interval_ms;
        workers[worker_index].client_timeout_ms = config->timeouts.client_idle_ms;
        workers[worker_index].result = 0;
        workers[worker_index].poll_entries = (janus_server_poll_entry_t *)janus_pool_calloc(
            config->pool, listener_index, sizeof(*workers[worker_index].poll_entries));
        if (workers[worker_index].poll_entries == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating worker poll entries");
            janus_server_close_listeners(listeners, listener_index);
            janus_net_shutdown();
            return -ENOMEM;
        }
    }

    if (logger != NULL) {
        JANUS_LOG_INFO(logger, "server", "starting %zu worker(s)", worker_count);
    }

    for (worker_index = 0; worker_index < worker_count; worker_index++) {
        if (janus_thread_create(&threads[worker_index], janus_server_worker_main,
                                &workers[worker_index]) != 0) {
            JANUS_ERROR_SET(error, -EIO, "failed to start server worker");
            janus_server_stop_requested = 1;
            break;
        }
        created_workers++;
    }

    for (worker_index = 0; worker_index < created_workers; worker_index++) {
        (void)janus_thread_join(&threads[worker_index]);
    }

    if (created_workers != worker_count) {
        result = -1;
    } else {
        for (worker_index = 0; worker_index < worker_count; worker_index++) {
            if (workers[worker_index].result != 0) {
                result = -1;
                break;
            }
        }
    }

    if (result == 0 && janus_server_reload_requested && !janus_server_stop_requested) {
        result = JANUS_SERVER_RUN_RELOAD;
    }

    janus_http_proxy_shutdown();
    janus_server_close_listeners(listeners, listener_index);
    janus_net_shutdown();
    return result;
}
