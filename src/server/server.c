#include "janus/server/server.h"

#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"
#include "janus/http/connection.h"
#include "janus/http/h2.h"
#include "janus/http/h2_serve.h"
#include "janus/http/proxy.h"
#include "janus/http/router.h"
#include "janus/platform/net.h"
#include "janus/platform/poll.h"
#include "janus/platform/thread.h"
#include "janus/platform/tls.h"
#include "janus/server/metrics.h"
#include "janus/server/worker_conn.h"

#if defined(_WIN32)
#include <windows.h>
#include <winsock2.h>
#else
#include <grp.h>
#include <pwd.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <unistd.h>
#endif

typedef struct janus_server_listener {
    janus_socket_t fd;
    const janus_server_config_t *server;
    janus_router_t *router;
    janus_tls_context_t *tls;
} janus_server_listener_t;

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

typedef struct janus_server_admin {
    janus_socket_t fd;
    janus_logger_t *logger;
    atomic_bool stop;
} janus_server_admin_t;

static int janus_server_write_all(janus_io_t *io, const void *data, size_t length) {
    const unsigned char *bytes = (const unsigned char *)data;
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(io, bytes + offset, length - offset, &written);

        if (result != 0 || written == 0) {
            return -1;
        }
        offset += written;
    }
    return 0;
}

static void janus_server_admin_serve(janus_io_t *io) {
    char request[2048];
    janus_buffer_t body;
    char header[256];
    size_t used = 0;
    size_t header_len;
    const char *path;
    const char *path_end;
    int status = 200;
    bool metrics = false;
    bool health = false;

    while (used < sizeof(request) - 1u) {
        size_t bytes_read = 0;

        if (janus_io_read(io, request + used, sizeof(request) - 1u - used, &bytes_read) != 0 ||
            bytes_read == 0) {
            return;
        }
        used += bytes_read;
        request[used] = '\0';
        if (memchr(request, '\n', used) != NULL) {
            break;
        }
    }

    path = memchr(request, ' ', used);
    if (path == NULL) {
        return;
    }
    path++;
    path_end = memchr(path, ' ', used - (size_t)(path - request));
    if (path_end == NULL) {
        return;
    }
    metrics = (size_t)(path_end - path) == 8u && memcmp(path, "/metrics", 8) == 0;
    health = (size_t)(path_end - path) == 8u && memcmp(path, "/healthz", 8) == 0;

    if (janus_buffer_init(&body, 512) != 0) {
        return;
    }
    if (metrics) {
        if (janus_metrics_render(&body) != 0) {
            janus_buffer_clear(&body);
            (void)janus_buffer_append_str(&body, "metrics unavailable\n");
            status = 500;
        }
    } else if (health) {
        (void)janus_buffer_append_str(&body, "ok\n");
    } else {
        (void)janus_buffer_append_str(&body, "not found\n");
        status = 404;
    }

    header_len = (size_t)snprintf(
        header, sizeof(header),
        "HTTP/1.1 %d %s\r\nContent-Type: text/plain\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n",
        status, status == 200 ? "OK" : (status == 404 ? "Not Found" : "Internal Server Error"),
        janus_buffer_length(&body));
    if (header_len < sizeof(header)) {
        (void)janus_server_write_all(io, header, header_len);
        (void)janus_server_write_all(io, janus_buffer_const_data(&body),
                                     janus_buffer_length(&body));
    }
    janus_buffer_free(&body);
}

static int janus_server_admin_main(void *argument) {
    janus_server_admin_t *admin = (janus_server_admin_t *)argument;

    while (!atomic_load_explicit(&admin->stop, memory_order_acquire)) {
        janus_poll_entry_t entry;
        janus_error_t poll_error;
        int polled;

        entry.fd = admin->fd;
        entry.want_read = true;
        entry.want_write = false;
        entry.readable = false;
        janus_error_clear(&poll_error);
        polled = janus_poll_wait(&entry, 1, 500, &poll_error);
        if (polled < 0) {
            if (admin->logger != NULL) {
                JANUS_LOG_WARN(admin->logger, "admin", "poll failed: %s", poll_error.message);
            }
            break;
        }
        if (polled == 0 || !entry.readable) {
            continue;
        }
        for (;;) {
            janus_socket_t client = JANUS_INVALID_SOCKET;
            char peer[64];
            janus_io_t io;
            int result = janus_net_accept(admin->fd, &client, peer, sizeof(peer), NULL);

            if (result == -EAGAIN) {
                break;
            }
            if (result != 0) {
                break;
            }
            (void)janus_net_set_nonblocking(client, false);
            (void)janus_net_set_recv_timeout(client, 5000);
            (void)janus_net_set_send_timeout(client, 5000);
            janus_io_init(&io, client);
            janus_server_admin_serve(&io);
            janus_net_close(client);
        }
    }
    return 0;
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

#define JANUS_SERVER_DRAIN_TIMEOUT_MS 5000u
#define JANUS_SERVER_CONN_MAX_POLL 129u

typedef struct janus_server_worker {
    janus_server_listener_t *listeners;
    size_t listener_count;
    janus_logger_t *logger;
    const janus_http_limits_t *limits;
    uint32_t poll_timeout_ms;
    uint32_t client_timeout_ms;
    int result;
} janus_server_worker_t;

typedef struct janus_server_conn_set {
    janus_worker_conn_t **conns;
    size_t *offsets;
    size_t *counts;
    size_t count;
    size_t capacity;
} janus_server_conn_set_t;

static int janus_server_conn_set_reserve(janus_server_conn_set_t *set, size_t need) {
    size_t capacity;
    janus_worker_conn_t **conns;
    size_t *offsets;
    size_t *counts;

    if (need <= set->capacity) {
        return 0;
    }
    capacity = set->capacity == 0 ? 8u : set->capacity;
    while (capacity < need) {
        if (capacity > SIZE_MAX / 2u) {
            return -ENOMEM;
        }
        capacity *= 2u;
    }
    conns = (janus_worker_conn_t **)realloc(set->conns, capacity * sizeof(*conns));
    if (conns == NULL) {
        return -ENOMEM;
    }
    set->conns = conns;
    offsets = (size_t *)realloc(set->offsets, capacity * sizeof(*offsets));
    if (offsets == NULL) {
        return -ENOMEM;
    }
    set->offsets = offsets;
    counts = (size_t *)realloc(set->counts, capacity * sizeof(*counts));
    if (counts == NULL) {
        return -ENOMEM;
    }
    set->counts = counts;
    set->capacity = capacity;
    return 0;
}

static void janus_server_conn_set_free(janus_server_conn_set_t *set) {
    free(set->counts);
    free(set->offsets);
    free(set->conns);
    memset(set, 0, sizeof(*set));
}

static void janus_server_worker_close_conn(janus_worker_conn_t *conn) {
    janus_socket_t fd = janus_worker_conn_fd(conn);

    janus_metrics_record_io((uint64_t)janus_worker_conn_bytes_read(conn),
                            (uint64_t)janus_worker_conn_bytes_written(conn));
    janus_metrics_record_connection(false);
    janus_worker_conn_destroy(conn);
    if (janus_net_is_valid(fd)) {
        janus_net_close(fd);
    }
}

static int janus_server_worker_main(void *argument) {
    janus_server_worker_t *worker = (janus_server_worker_t *)argument;
    janus_server_conn_set_t set;
    janus_poll_entry_t *entries = NULL;
    size_t entry_capacity = 0;
    bool draining = false;
    uint64_t drain_deadline_ns = 0;
    int result = 0;
    size_t index;

    memset(&set, 0, sizeof(set));
    for (;;) {
        size_t listener_count;
        size_t poll_conn_count;
        size_t used = 0;
        size_t needed;
        int timeout_ms;
        int polled;
        janus_error_t poll_error;

        if (!draining && janus_server_should_stop()) {
            draining = true;
            drain_deadline_ns =
                janus_monotonic_ns() + ((uint64_t)JANUS_SERVER_DRAIN_TIMEOUT_MS * 1000000ULL);
            for (index = 0; index < set.count; index++) {
                janus_worker_conn_set_drain(set.conns[index], true);
            }
        }
        if (draining) {
            if (set.count == 0 || janus_monotonic_ns() >= drain_deadline_ns) {
                break;
            }
        }
        listener_count = draining ? 0 : worker->listener_count;
        poll_conn_count = set.count;
        needed = listener_count + (poll_conn_count * JANUS_SERVER_CONN_MAX_POLL);
        if (needed > entry_capacity) {
            size_t capacity = entry_capacity == 0 ? 16u : entry_capacity;
            janus_poll_entry_t *grown;

            while (capacity < needed) {
                if (capacity > SIZE_MAX / 2u) {
                    result = -1;
                    goto done;
                }
                capacity *= 2u;
            }
            grown = (janus_poll_entry_t *)realloc(entries, capacity * sizeof(*entries));
            if (grown == NULL) {
                result = -1;
                janus_server_stop_requested = 1;
                goto done;
            }
            entries = grown;
            entry_capacity = capacity;
        }
        for (index = 0; index < listener_count; index++) {
            entries[used] = (janus_poll_entry_t){0};
            entries[used].fd = worker->listeners[index].fd;
            entries[used].want_read = true;
            used++;
        }
        for (index = 0; index < poll_conn_count; index++) {
            set.offsets[index] = used;
            set.counts[index] =
                janus_worker_conn_poll(set.conns[index], &entries[used], entry_capacity - used);
            used += set.counts[index];
        }
        if (used == 0) {
            janus_thread_sleep_ms(worker->poll_timeout_ms);
            continue;
        }
        timeout_ms = (int)worker->poll_timeout_ms;
        if (draining) {
            uint64_t now = janus_monotonic_ns();
            uint64_t remaining =
                drain_deadline_ns > now ? (drain_deadline_ns - now) / 1000000ULL : 0;

            if (remaining < (uint64_t)timeout_ms) {
                timeout_ms = (int)remaining;
            }
        }
        janus_error_clear(&poll_error);
        polled = janus_poll_wait(entries, used, timeout_ms, &poll_error);
        if (polled < 0) {
            result = -1;
            janus_server_stop_requested = 1;
            if (worker->logger != NULL) {
                JANUS_LOG_ERROR(worker->logger, "server", "poll failed: %s", poll_error.message);
            }
            break;
        }
        if (!draining) {
            for (index = 0; index < worker->listener_count; index++) {
                if (!entries[index].readable) {
                    continue;
                }
                for (;;) {
                    janus_socket_t client = JANUS_INVALID_SOCKET;
                    char peer[64];
                    janus_error_t accept_error;
                    janus_error_t conn_error;
                    janus_worker_conn_options_t options;
                    janus_worker_conn_t *conn;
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
                                JANUS_LOG_WARN(worker->logger, "server",
                                               "accept backlog exhausted");
                            } else {
                                JANUS_LOG_WARN(worker->logger, "server", "accept failed: %s",
                                               accept_error.message);
                            }
                        }
                        break;
                    }
                    options.server = worker->listeners[index].server;
                    options.router = worker->listeners[index].router;
                    options.tls = worker->listeners[index].tls;
                    options.logger = worker->logger;
                    options.limits = worker->limits;
                    options.client_idle_ms = worker->client_timeout_ms;
                    janus_error_clear(&conn_error);
                    conn = janus_worker_conn_create(client, peer, &options, &conn_error);
                    if (conn == NULL) {
                        if (worker->logger != NULL) {
                            JANUS_LOG_WARN(worker->logger, "server", "connection setup failed: %s",
                                           conn_error.message);
                        }
                        janus_net_close(client);
                        continue;
                    }
                    if (janus_server_conn_set_reserve(&set, set.count + 1u) != 0) {
                        janus_worker_conn_destroy(conn);
                        janus_net_close(client);
                        result = -1;
                        break;
                    }
                    set.conns[set.count++] = conn;
                    janus_metrics_record_connection(true);
                }
                if (result != 0) {
                    break;
                }
            }
        }
        if (result != 0) {
            break;
        }
        for (index = 0; index < poll_conn_count; index++) {
            janus_error_t step_error;
            int step_result;

            if (set.counts[index] == 0) {
                continue;
            }
            janus_error_clear(&step_error);
            step_result = janus_worker_conn_step(set.conns[index], &entries[set.offsets[index]],
                                                 set.counts[index], &step_error);
            if (step_result != 0 && worker->logger != NULL) {
                JANUS_LOG_WARN(worker->logger, "server", "connection error: %s",
                               step_error.message);
            }
        }
        {
            size_t write_index = 0;

            for (index = 0; index < set.count; index++) {
                if (janus_worker_conn_finished(set.conns[index])) {
                    janus_server_worker_close_conn(set.conns[index]);
                } else {
                    if (write_index != index) {
                        set.conns[write_index] = set.conns[index];
                    }
                    write_index++;
                }
            }
            set.count = write_index;
        }
    }

done:
    for (index = 0; index < set.count; index++) {
        janus_server_worker_close_conn(set.conns[index]);
    }
    free(entries);
    janus_server_conn_set_free(&set);
    worker->result = result;
    return 0;
}

static int janus_server_validate_upstream_tls(const janus_config_t *config, janus_error_t *error) {
#if defined(JANUS_TLS)
    (void)config;
    (void)error;
    return 0;
#else
    size_t server_index;

    for (server_index = 0; server_index < config->http.server_count; server_index++) {
        const janus_server_config_t *server = &config->http.servers[server_index];
        size_t route_index;

        for (route_index = 0; route_index < server->route_count; route_index++) {
            const janus_route_config_t *route = &server->routes[route_index];
            size_t handler_index;

            for (handler_index = 0; handler_index < route->handler_count; handler_index++) {
                const janus_handler_config_t *handler = &route->handlers[handler_index];
                size_t upstream_index;

                if (handler->type != JANUS_HANDLER_REVERSE_PROXY) {
                    continue;
                }
                for (upstream_index = 0; upstream_index < handler->as.reverse_proxy.upstream_count;
                     upstream_index++) {
                    if (handler->as.reverse_proxy.upstreams[upstream_index].tls) {
                        JANUS_ERROR_SET(error, -ENOTSUP,
                                        "upstream TLS requires a build with TLS=1");
                        return -ENOTSUP;
                    }
                }
            }
        }
    }
    return 0;
#endif
}

static int janus_server_apply_rlimit(uint32_t limit, janus_error_t *error) {
#if defined(_WIN32)
    (void)limit;
    (void)error;
    return 0;
#else
    struct rlimit value;

    if (limit == 0) {
        return 0;
    }
    value.rlim_cur = (rlim_t)limit;
    value.rlim_max = (rlim_t)limit;
    if (setrlimit(RLIMIT_NOFILE, &value) != 0) {
        int code = errno != 0 ? -errno : -EIO;

        JANUS_ERROR_SET(error, code, "failed to set RLIMIT_NOFILE: %s", strerror(errno));
        return code;
    }
    return 0;
#endif
}

static int janus_server_apply_privileges(const janus_server_run_options_t *options,
                                         janus_error_t *error) {
#if defined(_WIN32)
    (void)options;
    (void)error;
    return 0;
#else
    if (options == NULL || !options->drop_privileges) {
        return 0;
    }
    if (options->user != NULL && options->gid >= 0 &&
        initgroups(options->user, (gid_t)options->gid) != 0) {
        int code = errno != 0 ? -errno : -EIO;

        JANUS_ERROR_SET(error, code, "failed to initialize supplementary groups: %s",
                        strerror(errno));
        return code;
    }
    if (options->gid >= 0 && setgid((gid_t)options->gid) != 0) {
        int code = errno != 0 ? -errno : -EIO;

        JANUS_ERROR_SET(error, code, "failed to drop group privileges: %s", strerror(errno));
        return code;
    }
    if (options->uid >= 0 && setuid((uid_t)options->uid) != 0) {
        int code = errno != 0 ? -errno : -EIO;

        JANUS_ERROR_SET(error, code, "failed to drop user privileges: %s", strerror(errno));
        return code;
    }
    return 0;
#endif
}

int janus_server_run_workers(const janus_config_t *config, janus_logger_t *logger,
                             const janus_server_run_options_t *options, janus_error_t *error) {
    size_t total_listeners = 0;
    size_t listener_index = 0;
    size_t server_index;
    janus_server_listener_t *listeners;
    janus_server_worker_t *workers = NULL;
    janus_thread_t *threads = NULL;
    size_t worker_count = 0;
    size_t worker_index;
    size_t created_workers = 0;
    janus_thread_t admin_thread;
    janus_server_admin_t admin;
    bool admin_started = false;
    int result = 0;

    if (config == NULL || config->pool == NULL || !config->has_http ||
        config->http.server_count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "configuration has no HTTP servers");
        return -EINVAL;
    }
    if (janus_server_validate_upstream_tls(config, error) != 0) {
        return -ENOTSUP;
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

    result = janus_server_apply_rlimit(config->process.rlimit_nofile, error);
    if (result != 0) {
        return result;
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
                {
                    int tls_result = 0;
                    size_t cert_index;

                    for (cert_index = 0; cert_index < server->tls_cert_count && tls_result == 0;
                         cert_index++) {
                        const janus_tls_cert_config_t *cert = &server->tls_certs[cert_index];
                        const char **names = NULL;
                        size_t *name_lens = NULL;
                        size_t name_index;

                        if (cert->name_count != 0) {
                            names = (const char **)calloc(cert->name_count, sizeof(*names));
                            name_lens = (size_t *)calloc(cert->name_count, sizeof(*name_lens));
                            if (names == NULL || name_lens == NULL) {
                                free(names);
                                free(name_lens);
                                tls_result = -ENOMEM;
                                JANUS_ERROR_SET(&local_error, -ENOMEM,
                                                "out of memory configuring TLS names");
                                break;
                            }
                            for (name_index = 0; name_index < cert->name_count; name_index++) {
                                names[name_index] = cert->names[name_index].name;
                                name_lens[name_index] = cert->names[name_index].name_len;
                            }
                        }
                        tls_result = janus_tls_context_add_certificate(
                            listeners[listener_index].tls, cert->cert, cert->key, names, name_lens,
                            cert->name_count, &local_error);
                        free(names);
                        free(name_lens);
                    }
                    if (tls_result == 0 &&
                        (server->tls_client_auth != JANUS_TLS_CLIENT_AUTH_NONE ||
                         server->tls_client_ca != NULL || server->tls_client_crl != NULL)) {
                        tls_result = janus_tls_context_set_client_auth(
                            listeners[listener_index].tls, server->tls_client_auth,
                            server->tls_client_ca, server->tls_client_crl, server->tls_verify_depth,
                            &local_error);
                    }
                    if (tls_result != 0) {
                        JANUS_ERROR_SET(error, local_error.code != 0 ? local_error.code : -EIO,
                                        "failed to configure TLS: %s", local_error.message);
                        janus_net_close(fd);
                        janus_server_close_listeners(listeners, listener_index);
                        janus_net_shutdown();
                        return local_error.code != 0 ? local_error.code : -EIO;
                    }
                }
                {
                    static const char *const alpn[] = {"h2", "http/1.1"};

                    if (janus_tls_context_set_alpn(listeners[listener_index].tls, alpn, 2,
                                                   &local_error) != 0) {
                        JANUS_ERROR_SET(error, local_error.code, "failed to configure ALPN: %s",
                                        local_error.message);
                        janus_net_close(fd);
                        janus_server_close_listeners(listeners, listener_index);
                        janus_net_shutdown();
                        return local_error.code != 0 ? local_error.code : -EIO;
                    }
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

    result = janus_server_apply_privileges(options, error);
    if (result != 0) {
        janus_server_close_listeners(listeners, listener_index);
        janus_net_shutdown();
        return result;
    }

    janus_server_stop_requested = 0;
    janus_server_reload_requested = 0;
    janus_server_install_signals();
    janus_http_proxy_set_runtime(config);

    if (options == NULL || options->enable_health) {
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

    if (created_workers == worker_count && config->admin.enabled &&
        (options == NULL || options->enable_admin)) {
        char *admin_host = NULL;
        uint16_t admin_port = 0;
        janus_error_t admin_error;

        janus_error_clear(&admin_error);
        if (janus_server_parse_listen(config->pool, config->admin.listen, &admin_host, &admin_port,
                                      &admin_error) == 0 &&
            janus_net_listen(admin_host, admin_port, 64, &admin.fd, &admin_error) == 0) {
            (void)janus_net_set_nonblocking(admin.fd, true);
            admin.logger = logger;
            atomic_init(&admin.stop, false);
            if (janus_thread_create(&admin_thread, janus_server_admin_main, &admin) == 0) {
                admin_started = true;
            } else {
                janus_net_close(admin.fd);
                if (logger != NULL) {
                    JANUS_LOG_WARN(logger, "admin", "failed to start admin thread");
                }
            }
        } else if (logger != NULL) {
            JANUS_LOG_WARN(logger, "admin", "failed to start admin listener: %s",
                           admin_error.message);
        }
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

    if (admin_started) {
        atomic_store_explicit(&admin.stop, true, memory_order_release);
        (void)janus_thread_join(&admin_thread);
        janus_net_close(admin.fd);
    }

    janus_http_proxy_shutdown();
    janus_server_close_listeners(listeners, listener_index);
    janus_net_shutdown();
    return result;
}
