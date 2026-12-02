#include "janus/platform/io.h"

#include <errno.h>
#include <limits.h>

#if defined(_WIN32)
#include <windows.h>
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <unistd.h>
#endif

#if defined(JANUS_TLS)
#include "janus/platform/tls.h"
#endif

void janus_io_init(janus_io_t *io, janus_socket_t fd) {
    if (io == NULL) {
        return;
    }

    io->fd = fd;
    io->bytes_read = 0;
    io->bytes_written = 0;
    io->closed = false;
    io->tls = NULL;
}

void janus_io_set_tls(janus_io_t *io, void *tls) {
    if (io != NULL) {
        io->tls = tls;
    }
}

void janus_io_tls_destroy(janus_io_t *io) {
#if defined(JANUS_TLS)
    if (io != NULL && io->tls != NULL) {
        janus_tls_connection_destroy((janus_tls_connection_t *)io->tls);
        io->tls = NULL;
    }
#else
    (void)io;
#endif
}

int janus_io_read(janus_io_t *io, void *buffer, size_t length, size_t *bytes_read) {
    if (io == NULL || bytes_read == NULL) {
        return -EINVAL;
    }

    *bytes_read = 0;

    if (length == 0) {
        return 0;
    }
    if (buffer == NULL) {
        return -EINVAL;
    }
    if (!janus_net_is_valid(io->fd)) {
        return -EBADF;
    }

#if defined(JANUS_TLS)
    if (io->tls != NULL) {
        int result = janus_tls_read((janus_tls_connection_t *)io->tls, buffer, length, bytes_read);

        if (result == 0) {
            io->bytes_read += (uint64_t)*bytes_read;
        }
        return result;
    }
#endif

#if defined(_WIN32)
    {
        int received;

        if (length > (size_t)INT_MAX) {
            length = (size_t)INT_MAX;
        }

        do {
            received = recv((SOCKET)io->fd, (char *)buffer, (int)length, 0);
        } while (received < 0 && WSAGetLastError() == WSAEINTR);

        if (received < 0) {
            return janus_net_last_error();
        }

        *bytes_read = (size_t)received;
        io->bytes_read += (uint64_t)received;
    }
#else
    {
        ssize_t received;

        do {
            received = recv(io->fd, buffer, length, 0);
        } while (received < 0 && errno == EINTR);

        if (received < 0) {
            return janus_net_last_error();
        }

        *bytes_read = (size_t)received;
        io->bytes_read += (uint64_t)received;
    }
#endif

    return 0;
}

int janus_io_peek(janus_io_t *io, void *buffer, size_t length, size_t *bytes_read) {
    if (io == NULL || bytes_read == NULL) {
        return -EINVAL;
    }
    *bytes_read = 0;
    if (length == 0) {
        return 0;
    }
    if (buffer == NULL) {
        return -EINVAL;
    }
    if (!janus_net_is_valid(io->fd)) {
        return -EBADF;
    }
#if defined(JANUS_TLS)
    if (io->tls != NULL) {
        return -ENOTSUP;
    }
#endif
#if defined(_WIN32)
    {
        int received;

        if (length > (size_t)INT_MAX) {
            length = (size_t)INT_MAX;
        }
        do {
            received = recv((SOCKET)io->fd, (char *)buffer, (int)length, MSG_PEEK);
        } while (received < 0 && WSAGetLastError() == WSAEINTR);
        if (received < 0) {
            return janus_net_last_error();
        }
        *bytes_read = (size_t)received;
    }
#else
    {
        ssize_t received;

        do {
            received = recv(io->fd, buffer, length, MSG_PEEK);
        } while (received < 0 && errno == EINTR);
        if (received < 0) {
            return janus_net_last_error();
        }
        *bytes_read = (size_t)received;
    }
#endif
    return 0;
}

int janus_io_write(janus_io_t *io, const void *buffer, size_t length, size_t *bytes_written) {
    if (io == NULL || bytes_written == NULL) {
        return -EINVAL;
    }

    *bytes_written = 0;

    if (length == 0) {
        return 0;
    }
    if (buffer == NULL) {
        return -EINVAL;
    }
    if (!janus_net_is_valid(io->fd)) {
        return -EBADF;
    }

#if defined(JANUS_TLS)
    if (io->tls != NULL) {
        int result =
            janus_tls_write((janus_tls_connection_t *)io->tls, buffer, length, bytes_written);

        if (result == 0) {
            io->bytes_written += (uint64_t)*bytes_written;
        }
        return result;
    }
#endif

#if defined(_WIN32)
    {
        int sent;

        if (length > (size_t)INT_MAX) {
            length = (size_t)INT_MAX;
        }

        do {
            sent = send((SOCKET)io->fd, (const char *)buffer, (int)length, 0);
        } while (sent < 0 && WSAGetLastError() == WSAEINTR);

        if (sent < 0) {
            return janus_net_last_error();
        }
        if (sent == 0) {
            return -EIO;
        }

        *bytes_written = (size_t)sent;
        io->bytes_written += (uint64_t)sent;
    }
#else
    {
        ssize_t sent;

        do {
#if defined(MSG_NOSIGNAL)
            sent = send(io->fd, buffer, length, MSG_NOSIGNAL);
#else
            sent = send(io->fd, buffer, length, 0);
#endif
        } while (sent < 0 && errno == EINTR);

        if (sent < 0) {
            return janus_net_last_error();
        }
        if (sent == 0) {
            return -EIO;
        }

        *bytes_written = (size_t)sent;
        io->bytes_written += (uint64_t)sent;
    }
#endif

    return 0;
}

int janus_io_shutdown_write(janus_io_t *io) {
    int result;

    if (io == NULL) {
        return -EINVAL;
    }

#if defined(JANUS_TLS)
    if (io->tls != NULL) {
        result = janus_tls_shutdown((janus_tls_connection_t *)io->tls);
        if (result == 0) {
            io->closed = true;
        }
        return result;
    }
#endif

    result = janus_net_shutdown_write(io->fd);
    if (result == 0) {
        io->closed = true;
    }
    return result;
}
