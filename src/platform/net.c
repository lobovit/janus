#include "janus/platform/net.h"

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"

#if defined(_WIN32)
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#if defined(_WIN32)
static int janus_net_map_windows_error(DWORD code) {
    switch (code) {
        case ERROR_INVALID_HANDLE:
            return -EBADF;
        case ERROR_INVALID_PARAMETER:
            return -EINVAL;
        case ERROR_NOT_ENOUGH_MEMORY:
            return -ENOMEM;
        default:
            return -EIO;
    }
}

static int janus_net_map_wsa_error(int code) {
    switch (code) {
        case WSAEWOULDBLOCK:
            return -EAGAIN;
        case WSAEINPROGRESS:
            return -EINPROGRESS;
        case WSAEALREADY:
            return -EALREADY;
        case WSAECONNRESET:
            return -ECONNRESET;
        case WSAECONNREFUSED:
            return -ECONNREFUSED;
        case WSAECONNABORTED:
            return -ECONNABORTED;
        case WSAETIMEDOUT:
            return -ETIMEDOUT;
        case WSAEADDRINUSE:
            return -EADDRINUSE;
        case WSAEADDRNOTAVAIL:
            return -EADDRNOTAVAIL;
        case WSAENETUNREACH:
            return -ENETUNREACH;
        case WSAEHOSTUNREACH:
            return -EHOSTUNREACH;
        case WSAEMFILE:
            return -EMFILE;
        case WSAENOBUFS:
            return -ENOBUFS;
        case WSAEACCES:
            return -EACCES;
        case WSAEINVAL:
            return -EINVAL;
        case WSAENOTSOCK:
            return -EBADF;
        case WSAESHUTDOWN:
            return -EPIPE;
        case WSAENOTCONN:
            return -ENOTCONN;
        case WSAEISCONN:
            return -EISCONN;
        case WSAEMSGSIZE:
            return -EMSGSIZE;
        default:
            return -EIO;
    }
}
#endif

static int janus_net_set_int_option(janus_socket_t fd, int level, int option, int value) {
#if defined(_WIN32)
    const char *pointer = (const char *)&value;
    int length = (int)sizeof(value);

    if (setsockopt((SOCKET)fd, level, option, pointer, length) != 0) {
        return janus_net_last_error();
    }
#else
    const void *pointer = &value;
    socklen_t length = (socklen_t)sizeof(value);

    if (setsockopt(fd, level, option, pointer, length) != 0) {
        return -errno;
    }
#endif
    return 0;
}

static void janus_net_format_address(const struct sockaddr_storage *address, char *buffer,
                                     size_t capacity) {
    if (address == NULL || buffer == NULL || capacity == 0) {
        return;
    }

    buffer[0] = '\0';

#if defined(_WIN32)
    {
        size_t length = capacity;
        if (address->ss_family == AF_INET) {
            const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)(const void *)address;
            (void)inet_ntop(AF_INET, &ipv4->sin_addr, buffer, length);
        } else if (address->ss_family == AF_INET6) {
            const struct sockaddr_in6 *ipv6 = (const struct sockaddr_in6 *)(const void *)address;
            (void)inet_ntop(AF_INET6, &ipv6->sin6_addr, buffer, length);
        }
    }
#else
    {
        socklen_t length;
        if (capacity > (size_t)0x7fffffffu) {
            capacity = (size_t)0x7fffffffu;
        }
        length = (socklen_t)capacity;
        if (address->ss_family == AF_INET) {
            const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)(const void *)address;
            (void)inet_ntop(AF_INET, &ipv4->sin_addr, buffer, length);
        } else if (address->ss_family == AF_INET6) {
            const struct sockaddr_in6 *ipv6 = (const struct sockaddr_in6 *)(const void *)address;
            (void)inet_ntop(AF_INET6, &ipv6->sin6_addr, buffer, length);
        }
    }
#endif
}

#define JANUS_NET_DNS_MAX_ENTRIES 64u
#define JANUS_NET_DNS_KEY_SIZE 280u
#define JANUS_NET_DNS_DEFAULT_TTL_MS 60000u

typedef struct janus_net_dns_entry {
    char key[JANUS_NET_DNS_KEY_SIZE];
    struct addrinfo *result;
    uint64_t expires_ns;
    unsigned int refs;
    struct janus_net_dns_entry *next;
} janus_net_dns_entry_t;

static janus_net_dns_entry_t *janus_net_dns_entries;
static size_t janus_net_dns_count;
static atomic_flag janus_net_dns_lock = ATOMIC_FLAG_INIT;
static atomic_uint janus_net_dns_ttl_ms = JANUS_NET_DNS_DEFAULT_TTL_MS;
static atomic_uint_fast64_t janus_net_dns_hits;
static atomic_uint_fast64_t janus_net_dns_misses;

static void janus_net_dns_acquire_lock(void) {
    while (atomic_flag_test_and_set_explicit(&janus_net_dns_lock, memory_order_acquire)) {
    }
}

static void janus_net_dns_release_lock(void) {
    atomic_flag_clear_explicit(&janus_net_dns_lock, memory_order_release);
}

static void janus_net_dns_entry_free(janus_net_dns_entry_t *entry) {
    if (entry == NULL) {
        return;
    }
    freeaddrinfo(entry->result);
    free(entry);
}

static void janus_net_dns_free_list(janus_net_dns_entry_t *entry) {
    while (entry != NULL) {
        janus_net_dns_entry_t *next = entry->next;

        janus_net_dns_entry_free(entry);
        entry = next;
    }
}

static janus_net_dns_entry_t *janus_net_dns_unlink_expired_locked(uint64_t now) {
    janus_net_dns_entry_t **link = &janus_net_dns_entries;
    janus_net_dns_entry_t *expired = NULL;

    while (*link != NULL) {
        janus_net_dns_entry_t *entry = *link;

        if (entry->refs == 0 && entry->expires_ns <= now) {
            *link = entry->next;
            entry->next = expired;
            expired = entry;
            janus_net_dns_count--;
        } else {
            link = &entry->next;
        }
    }
    return expired;
}

static struct addrinfo *janus_net_dns_acquire(const char *host, const char *port_text,
                                              const struct addrinfo *hints,
                                              janus_net_dns_entry_t **handle_out,
                                              int *gai_status_out) {
    char key[JANUS_NET_DNS_KEY_SIZE];
    janus_net_dns_entry_t *entry;
    janus_net_dns_entry_t *expired;
    struct addrinfo *result = NULL;
    uint64_t now;
    int written;
    int gai_status;

    *handle_out = NULL;
    *gai_status_out = 0;
    written = snprintf(key, sizeof(key), "%s:%s", host, port_text);
    if (written < 0 || (size_t)written >= sizeof(key)) {
        gai_status = getaddrinfo(host, port_text, hints, &result);
        *gai_status_out = gai_status;
        return result;
    }
    now = janus_monotonic_ns();
    janus_net_dns_acquire_lock();
    for (entry = janus_net_dns_entries; entry != NULL; entry = entry->next) {
        if (entry->expires_ns > now && strcmp(entry->key, key) == 0) {
            entry->refs++;
            janus_net_dns_release_lock();
            atomic_fetch_add_explicit(&janus_net_dns_hits, 1u, memory_order_relaxed);
            *handle_out = entry;
            return entry->result;
        }
    }
    janus_net_dns_release_lock();
    atomic_fetch_add_explicit(&janus_net_dns_misses, 1u, memory_order_relaxed);

    gai_status = getaddrinfo(host, port_text, hints, &result);
    if (gai_status != 0) {
        *gai_status_out = gai_status;
        return NULL;
    }

    now = janus_monotonic_ns();
    janus_net_dns_acquire_lock();
    for (entry = janus_net_dns_entries; entry != NULL; entry = entry->next) {
        if (entry->expires_ns > now && strcmp(entry->key, key) == 0) {
            entry->refs++;
            janus_net_dns_release_lock();
            freeaddrinfo(result);
            *handle_out = entry;
            return entry->result;
        }
    }
    expired = janus_net_dns_unlink_expired_locked(now);
    if (janus_net_dns_count >= JANUS_NET_DNS_MAX_ENTRIES) {
        janus_net_dns_entry_t **link = &janus_net_dns_entries;

        while (*link != NULL) {
            if ((*link)->refs == 0) {
                janus_net_dns_entry_t *victim = *link;

                *link = victim->next;
                victim->next = expired;
                expired = victim;
                janus_net_dns_count--;
                break;
            }
            link = &(*link)->next;
        }
    }
    entry = NULL;
    if (janus_net_dns_count < JANUS_NET_DNS_MAX_ENTRIES) {
        entry = (janus_net_dns_entry_t *)calloc(1, sizeof(*entry));
        if (entry != NULL) {
            memcpy(entry->key, key, (size_t)written + 1u);
            entry->result = result;
            entry->expires_ns =
                now + ((uint64_t)atomic_load_explicit(&janus_net_dns_ttl_ms, memory_order_relaxed) *
                       1000000ULL);
            entry->refs = 1;
            entry->next = janus_net_dns_entries;
            janus_net_dns_entries = entry;
            janus_net_dns_count++;
        }
    }
    janus_net_dns_release_lock();
    janus_net_dns_free_list(expired);
    if (entry != NULL) {
        *handle_out = entry;
        return entry->result;
    }
    return result;
}

static void janus_net_dns_release(janus_net_dns_entry_t *entry) {
    janus_net_dns_entry_t **link;
    bool unlink_entry = false;

    if (entry == NULL) {
        return;
    }
    janus_net_dns_acquire_lock();
    if (entry->refs != 0) {
        entry->refs--;
    }
    if (entry->refs == 0 && entry->expires_ns <= janus_monotonic_ns()) {
        link = &janus_net_dns_entries;
        while (*link != NULL) {
            if (*link == entry) {
                *link = entry->next;
                janus_net_dns_count--;
                unlink_entry = true;
                break;
            }
            link = &(*link)->next;
        }
    }
    janus_net_dns_release_lock();
    if (unlink_entry) {
        janus_net_dns_entry_free(entry);
    }
}

static void janus_net_dns_done(janus_net_dns_entry_t *entry, struct addrinfo *result) {
    if (entry != NULL) {
        janus_net_dns_release(entry);
    } else {
        freeaddrinfo(result);
    }
}

void janus_net_dns_cache_flush(void) {
    janus_net_dns_entry_t *expired;
    janus_net_dns_entry_t *entry;

    janus_net_dns_acquire_lock();
    for (entry = janus_net_dns_entries; entry != NULL; entry = entry->next) {
        entry->expires_ns = 0;
    }
    expired = janus_net_dns_unlink_expired_locked(janus_monotonic_ns());
    janus_net_dns_release_lock();
    janus_net_dns_free_list(expired);
    atomic_store_explicit(&janus_net_dns_hits, 0u, memory_order_relaxed);
    atomic_store_explicit(&janus_net_dns_misses, 0u, memory_order_relaxed);
}

void janus_net_dns_cache_set_ttl_ms(uint32_t ttl_ms) {
    atomic_store_explicit(&janus_net_dns_ttl_ms, ttl_ms, memory_order_relaxed);
}

void janus_net_dns_cache_stats(uint64_t *hits, uint64_t *misses) {
    if (hits != NULL) {
        *hits = atomic_load_explicit(&janus_net_dns_hits, memory_order_relaxed);
    }
    if (misses != NULL) {
        *misses = atomic_load_explicit(&janus_net_dns_misses, memory_order_relaxed);
    }
}

int janus_net_init(void) {
#if defined(_WIN32)
    WSADATA data;

    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return janus_net_last_error();
    }
#endif
    return 0;
}

void janus_net_shutdown(void) {
    janus_net_dns_cache_flush();
#if defined(_WIN32)
    (void)WSACleanup();
#endif
}

int janus_net_last_error(void) {
#if defined(_WIN32)
    int code = WSAGetLastError();

    if (code == 0) {
        return -EIO;
    }
    return janus_net_map_wsa_error(code);
#else
    int saved = errno;

    if (saved == 0) {
        return -EIO;
    }
    return -saved;
#endif
}

bool janus_net_is_valid(janus_socket_t fd) {
#if defined(_WIN32)
    return fd != JANUS_INVALID_SOCKET;
#else
    return fd >= 0;
#endif
}

void janus_net_close(janus_socket_t fd) {
    if (!janus_net_is_valid(fd)) {
        return;
    }

#if defined(_WIN32)
    (void)closesocket((SOCKET)fd);
#else
    (void)close(fd);
#endif
}

int janus_net_set_nonblocking(janus_socket_t fd, bool enabled) {
    if (!janus_net_is_valid(fd)) {
        return -EBADF;
    }

#if defined(_WIN32)
    {
        u_long mode = enabled ? 1ul : 0ul;
        int result;

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wsign-conversion"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-conversion"
#endif
        result = ioctlsocket((SOCKET)fd, FIONBIO, &mode);
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

        if (result != 0) {
            return janus_net_last_error();
        }
    }
#else
    {
        int flags = fcntl(fd, F_GETFL, 0);

        if (flags < 0) {
            return -errno;
        }

        if (enabled) {
            flags |= O_NONBLOCK;
        } else {
            flags &= ~O_NONBLOCK;
        }

        if (fcntl(fd, F_SETFL, flags) < 0) {
            return -errno;
        }
    }
#endif
    return 0;
}

int janus_net_set_reuseaddr(janus_socket_t fd, bool enabled) {
    return janus_net_set_int_option(fd, SOL_SOCKET, SO_REUSEADDR, enabled ? 1 : 0);
}

int janus_net_set_reuseport(janus_socket_t fd, bool enabled) {
#if defined(SO_REUSEPORT)
    return janus_net_set_int_option(fd, SOL_SOCKET, SO_REUSEPORT, enabled ? 1 : 0);
#else
    (void)fd;
    (void)enabled;
    return -ENOSYS;
#endif
}

int janus_net_set_nodelay(janus_socket_t fd, bool enabled) {
    return janus_net_set_int_option(fd, IPPROTO_TCP, TCP_NODELAY, enabled ? 1 : 0);
}
int janus_net_set_keepalive(janus_socket_t fd, bool enabled) {
    return janus_net_set_int_option(fd, SOL_SOCKET, SO_KEEPALIVE, enabled ? 1 : 0);
}

static int janus_net_set_timeout(janus_socket_t fd, int option, uint32_t milliseconds) {
#if defined(_WIN32)
    DWORD timeout = (DWORD)milliseconds;

    if (setsockopt((SOCKET)fd, SOL_SOCKET, option, (const char *)&timeout, (int)sizeof(timeout)) !=
        0) {
        return janus_net_last_error();
    }
#else
    struct timeval timeout;

    timeout.tv_sec = (time_t)(milliseconds / 1000u);
    timeout.tv_usec = (suseconds_t)((milliseconds % 1000u) * 1000u);

    if (setsockopt(fd, SOL_SOCKET, option, &timeout, (socklen_t)sizeof(timeout)) != 0) {
        return -errno;
    }
#endif
    return 0;
}

int janus_net_set_recv_timeout(janus_socket_t fd, uint32_t milliseconds) {
    return janus_net_set_timeout(fd, SO_RCVTIMEO, milliseconds);
}

int janus_net_set_send_timeout(janus_socket_t fd, uint32_t milliseconds) {
    return janus_net_set_timeout(fd, SO_SNDTIMEO, milliseconds);
}

int janus_net_get_recv_timeout(janus_socket_t fd, uint32_t *milliseconds) {
    if (!janus_net_is_valid(fd) || milliseconds == NULL) {
        return -EINVAL;
    }
#if defined(_WIN32)
    {
        DWORD timeout = 0;
        int length = (int)sizeof(timeout);

        if (getsockopt((SOCKET)fd, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, &length) != 0) {
            return janus_net_last_error();
        }
        *milliseconds = (uint32_t)timeout;
    }
#else
    {
        struct timeval timeout;
        socklen_t length = (socklen_t)sizeof(timeout);

        if (getsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, &length) != 0) {
            return -errno;
        }
        *milliseconds =
            (uint32_t)((uint64_t)timeout.tv_sec * 1000u + (uint64_t)timeout.tv_usec / 1000u);
    }
#endif
    return 0;
}

int janus_net_set_close_on_exec(janus_socket_t fd, bool enabled) {
    if (!janus_net_is_valid(fd)) {
        return -EBADF;
    }

#if defined(_WIN32)
    {
        DWORD flags = enabled ? 0u : (DWORD)HANDLE_FLAG_INHERIT;

        if (!SetHandleInformation((HANDLE)(uintptr_t)fd, HANDLE_FLAG_INHERIT, flags)) {
            return janus_net_map_windows_error(GetLastError());
        }
    }
#else
    {
        int flags = fcntl(fd, F_GETFD, 0);

        if (flags < 0) {
            return -errno;
        }

        if (enabled) {
            flags |= FD_CLOEXEC;
        } else {
            flags &= ~FD_CLOEXEC;
        }

        if (fcntl(fd, F_SETFD, flags) < 0) {
            return -errno;
        }
    }
#endif
    return 0;
}

int janus_net_listen(const char *host, uint16_t port, int backlog, janus_socket_t *out_socket,
                     janus_error_t *err) {
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    struct addrinfo *entry;
    char port_text[8];
    int gai_status;
    int last_error = -EIO;

    if (out_socket == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "out_socket is NULL");
        return -EINVAL;
    }

    *out_socket = JANUS_INVALID_SOCKET;
    (void)snprintf(port_text, sizeof(port_text), "%u", (unsigned int)port);

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;

    gai_status = getaddrinfo(host, port_text, &hints, &result);
    if (gai_status != 0) {
        JANUS_ERROR_SET(err, -EINVAL, "getaddrinfo(%s:%s) failed: %s", host != NULL ? host : "*",
                        port_text, gai_strerror(gai_status));
        if (gai_status == EAI_AGAIN) {
            return -EAGAIN;
        }
        if (gai_status == EAI_MEMORY) {
            return -ENOMEM;
        }
        return -EINVAL;
    }

    if (backlog <= 0) {
        backlog = 128;
    }

    for (entry = result; entry != NULL; entry = entry->ai_next) {
        janus_socket_t fd =
            (janus_socket_t)socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        int bind_result;
        int listen_result;

        if (!janus_net_is_valid(fd)) {
            last_error = janus_net_last_error();
            continue;
        }

        (void)janus_net_set_reuseaddr(fd, true);
        (void)janus_net_set_reuseport(fd, true);
        (void)janus_net_set_close_on_exec(fd, true);
#if defined(IPV6_V6ONLY)
        if (entry->ai_family == AF_INET6) {
            (void)janus_net_set_int_option(fd, IPPROTO_IPV6, IPV6_V6ONLY, 0);
        }
#endif

#if defined(_WIN32)
        bind_result = bind((SOCKET)fd, entry->ai_addr, (int)entry->ai_addrlen);
#else
        bind_result = bind(fd, entry->ai_addr, entry->ai_addrlen);
#endif
        if (bind_result != 0) {
            last_error = janus_net_last_error();
            janus_net_close(fd);
            continue;
        }

#if defined(_WIN32)
        listen_result = listen((SOCKET)fd, backlog);
#else
        listen_result = listen(fd, backlog);
#endif
        if (listen_result != 0) {
            last_error = janus_net_last_error();
            janus_net_close(fd);
            continue;
        }

        *out_socket = fd;
        freeaddrinfo(result);
        return 0;
    }

    freeaddrinfo(result);

    {
        char message[128];
        (void)janus_strerror(last_error, message, sizeof(message));
        JANUS_ERROR_SET(err, last_error, "failed to listen on %s:%s: %s", host != NULL ? host : "*",
                        port_text, message);
    }
    return last_error;
}

int janus_net_accept(janus_socket_t listener, janus_socket_t *out_socket, char *peer,
                     size_t peer_cap, janus_error_t *err) {
    struct sockaddr_storage address;
    janus_socket_t accepted;

    if (out_socket == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "out_socket is NULL");
        return -EINVAL;
    }
    if (!janus_net_is_valid(listener)) {
        JANUS_ERROR_SET(err, -EBADF, "listener is not a valid socket");
        return -EBADF;
    }

    *out_socket = JANUS_INVALID_SOCKET;

#if defined(_WIN32)
    {
        int address_length = (int)sizeof(address);
        accepted =
            (janus_socket_t)accept((SOCKET)listener, (struct sockaddr *)&address, &address_length);
    }
#else
    {
        socklen_t address_length = (socklen_t)sizeof(address);
        accepted = (janus_socket_t)accept(listener, (struct sockaddr *)&address, &address_length);
    }
#endif

    if (!janus_net_is_valid(accepted)) {
        return janus_net_last_error();
    }

    if (peer != NULL && peer_cap > 0) {
        janus_net_format_address(&address, peer, peer_cap);
    }

    *out_socket = accepted;
    return 0;
}

int janus_net_connect(const char *host, uint16_t port, bool nonblocking, janus_socket_t *out_socket,
                      janus_error_t *err) {
    struct addrinfo hints;
    struct addrinfo *result = NULL;
    struct addrinfo *entry;
    janus_net_dns_entry_t *dns_entry = NULL;
    char port_text[8];
    int gai_status = 0;
    int last_error = -EIO;

    if (out_socket == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "out_socket is NULL");
        return -EINVAL;
    }
    if (host == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "host is NULL");
        return -EINVAL;
    }

    *out_socket = JANUS_INVALID_SOCKET;
    (void)snprintf(port_text, sizeof(port_text), "%u", (unsigned int)port);

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_NUMERICSERV;

    result = janus_net_dns_acquire(host, port_text, &hints, &dns_entry, &gai_status);
    if (result == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "getaddrinfo(%s:%s) failed: %s", host, port_text,
                        gai_strerror(gai_status));
        if (gai_status == EAI_AGAIN) {
            return -EAGAIN;
        }
        if (gai_status == EAI_MEMORY) {
            return -ENOMEM;
        }
        return -EINVAL;
    }

    for (entry = result; entry != NULL; entry = entry->ai_next) {
        janus_socket_t fd =
            (janus_socket_t)socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
        int connect_result;

        if (!janus_net_is_valid(fd)) {
            last_error = janus_net_last_error();
            continue;
        }

        (void)janus_net_set_close_on_exec(fd, true);

        if (nonblocking) {
            int result_code = janus_net_set_nonblocking(fd, true);
            if (result_code != 0) {
                last_error = result_code;
                janus_net_close(fd);
                continue;
            }
        }

#if defined(_WIN32)
        connect_result = connect((SOCKET)fd, entry->ai_addr, (int)entry->ai_addrlen);
#else
        connect_result = connect(fd, entry->ai_addr, entry->ai_addrlen);
#endif
        if (connect_result == 0) {
            *out_socket = fd;
            janus_net_dns_done(dns_entry, result);
            return 0;
        }

        last_error = janus_net_last_error();
        if (nonblocking &&
            (last_error == -EINPROGRESS || last_error == -EAGAIN || last_error == -EALREADY)) {
            *out_socket = fd;
            janus_net_dns_done(dns_entry, result);
            return -EINPROGRESS;
        }

        janus_net_close(fd);
    }

    janus_net_dns_done(dns_entry, result);

    {
        char message[128];
        (void)janus_strerror(last_error, message, sizeof(message));
        JANUS_ERROR_SET(err, last_error, "failed to connect to %s:%s: %s", host, port_text,
                        message);
    }
    return last_error;
}

int janus_net_wait_connected(janus_socket_t fd, uint32_t timeout_ms, janus_error_t *err) {
    int error_code = 0;

    if (!janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(err, -EBADF, "socket is not valid");
        return -EBADF;
    }

#if defined(_WIN32)
    {
        WSAPOLLFD descriptor;
        int result;
        int length = (int)sizeof(error_code);

        descriptor.fd = (SOCKET)fd;
        descriptor.events = POLLWRNORM;
        descriptor.revents = 0;
        do {
            result = WSAPoll(&descriptor, 1, (int)timeout_ms);
        } while (result == SOCKET_ERROR && WSAGetLastError() == WSAEINTR);
        if (result == 0) {
            JANUS_ERROR_SET(err, -ETIMEDOUT, "connect timed out");
            return -ETIMEDOUT;
        }
        if (result == SOCKET_ERROR) {
            return janus_net_last_error();
        }
        if (getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char *)&error_code, &length) != 0) {
            return janus_net_last_error();
        }
        if (error_code != 0) {
            int mapped = janus_net_map_wsa_error(error_code);

            JANUS_ERROR_SET(err, mapped, "connect failed");
            return mapped;
        }
    }
#else
    {
        struct pollfd descriptor;
        int result;
        socklen_t length = (socklen_t)sizeof(error_code);

        descriptor.fd = fd;
        descriptor.events = POLLOUT;
        descriptor.revents = 0;
        do {
            result = poll(&descriptor, 1, (int)timeout_ms);
        } while (result < 0 && errno == EINTR);
        if (result == 0) {
            JANUS_ERROR_SET(err, -ETIMEDOUT, "connect timed out");
            return -ETIMEDOUT;
        }
        if (result < 0) {
            JANUS_ERROR_SET(err, -errno, "connect poll failed");
            return -errno;
        }
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error_code, &length) != 0) {
            JANUS_ERROR_SET(err, -errno, "connect status failed");
            return -errno;
        }
        if (error_code != 0) {
            JANUS_ERROR_SET(err, -error_code, "connect failed");
            return -error_code;
        }
    }
#endif

    return 0;
}

int janus_net_connect_finish(janus_socket_t fd, janus_error_t *err) {
    int error_code = 0;

    if (!janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(err, -EBADF, "socket is not valid");
        return -EBADF;
    }
#if defined(_WIN32)
    {
        int length = (int)sizeof(error_code);

        if (getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char *)&error_code, &length) != 0) {
            return janus_net_last_error();
        }
        if (error_code != 0) {
            int mapped = janus_net_map_wsa_error(error_code);

            JANUS_ERROR_SET(err, mapped, "connect failed");
            return mapped;
        }
    }
#else
    {
        socklen_t length = (socklen_t)sizeof(error_code);

        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error_code, &length) != 0) {
            JANUS_ERROR_SET(err, -errno, "connect status failed");
            return -errno;
        }
        if (error_code != 0) {
            JANUS_ERROR_SET(err, -error_code, "connect failed");
            return -error_code;
        }
    }
#endif
    return 0;
}

int janus_net_local_port(janus_socket_t fd, uint16_t *out_port, janus_error_t *err) {
    struct sockaddr_storage address;

    if (out_port == NULL) {
        JANUS_ERROR_SET(err, -EINVAL, "out_port is NULL");
        return -EINVAL;
    }
    if (!janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(err, -EBADF, "socket is not valid");
        return -EBADF;
    }

#if defined(_WIN32)
    {
        int address_length = (int)sizeof(address);

        if (getsockname((SOCKET)fd, (struct sockaddr *)&address, &address_length) != 0) {
            return janus_net_last_error();
        }
    }
#else
    {
        socklen_t address_length = (socklen_t)sizeof(address);

        if (getsockname(fd, (struct sockaddr *)&address, &address_length) != 0) {
            return -errno;
        }
    }
#endif

    if (address.ss_family == AF_INET) {
        const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)(const void *)&address;
        *out_port = ntohs(ipv4->sin_port);
        return 0;
    }
    if (address.ss_family == AF_INET6) {
        const struct sockaddr_in6 *ipv6 = (const struct sockaddr_in6 *)(const void *)&address;
        *out_port = ntohs(ipv6->sin6_port);
        return 0;
    }

    JANUS_ERROR_SET(err, -EINVAL, "unsupported address family");
    return -EINVAL;
}

int janus_net_shutdown_write(janus_socket_t fd) {
    if (!janus_net_is_valid(fd)) {
        return -EBADF;
    }

#if defined(_WIN32)
    if (shutdown((SOCKET)fd, SD_SEND) != 0) {
        return janus_net_last_error();
    }
#else
    if (shutdown(fd, SHUT_WR) != 0) {
        return -errno;
    }
#endif
    return 0;
}

bool janus_net_idle_connection_usable(janus_socket_t fd) {
    char byte;
    int peek;

    if (!janus_net_is_valid(fd)) {
        return false;
    }

#if defined(_WIN32)
    {
        WSAPOLLFD descriptor;
        int result;

        descriptor.fd = (SOCKET)fd;
        descriptor.events = POLLRDNORM;
        descriptor.revents = 0;
        do {
            result = WSAPoll(&descriptor, 1, 0);
        } while (result == SOCKET_ERROR && WSAGetLastError() == WSAEINTR);
        if (result <= 0) {
            return result == 0;
        }
        if ((descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return false;
        }
        if ((descriptor.revents & POLLRDNORM) == 0) {
            return true;
        }
        peek = recv((SOCKET)fd, &byte, 1, MSG_PEEK);
        if (peek == 0) {
            return false;
        }
        if (peek == SOCKET_ERROR) {
            return WSAGetLastError() == WSAEWOULDBLOCK;
        }
        return false;
    }
#else
    {
        struct pollfd descriptor;
        int ready;

        descriptor.fd = fd;
        descriptor.events = POLLIN;
        descriptor.revents = 0;
        do {
            ready = poll(&descriptor, 1, 0);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0) {
            return ready == 0;
        }
        if ((descriptor.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return false;
        }
        if ((descriptor.revents & POLLIN) == 0) {
            return true;
        }
        peek = (int)recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
        if (peek == 0) {
            return false;
        }
        if (peek < 0) {
            return errno == EAGAIN || errno == EWOULDBLOCK;
        }
        return false;
    }
#endif
}
