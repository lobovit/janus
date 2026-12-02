#include "janus/platform/net.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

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
    char port_text[8];
    int gai_status;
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

    gai_status = getaddrinfo(host, port_text, &hints, &result);
    if (gai_status != 0) {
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
            freeaddrinfo(result);
            return 0;
        }

        last_error = janus_net_last_error();
        if (nonblocking &&
            (last_error == -EINPROGRESS || last_error == -EAGAIN || last_error == -EALREADY)) {
            *out_socket = fd;
            freeaddrinfo(result);
            return -EINPROGRESS;
        }

        janus_net_close(fd);
    }

    freeaddrinfo(result);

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
