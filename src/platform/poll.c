#include "janus/platform/poll.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <winsock2.h>
#else
#include <poll.h>
#endif

int janus_poll_wait(janus_poll_entry_t *entries, size_t count, int timeout_ms,
                    janus_error_t *error) {
    size_t index;
    int result;

    if (entries == NULL && count != 0) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid poll entries");
        return -EINVAL;
    }
    if (count == 0) {
        return 0;
    }
    if (count > (size_t)INT_MAX) {
        JANUS_ERROR_SET(error, -E2BIG, "too many poll entries");
        return -E2BIG;
    }

#if defined(_WIN32)
    {
        WSAPOLLFD *poll_fds = (WSAPOLLFD *)calloc(count, sizeof(*poll_fds));

        if (poll_fds == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory polling descriptors");
            return -ENOMEM;
        }
        for (index = 0; index < count; index++) {
            poll_fds[index].fd = (SOCKET)entries[index].fd;
            poll_fds[index].events = 0;
            if (entries[index].want_read) {
                poll_fds[index].events |= POLLRDNORM;
            }
            if (entries[index].want_write) {
                poll_fds[index].events |= POLLWRNORM;
            }
            entries[index].readable = false;
            entries[index].writable = false;
            entries[index].error = false;
        }
        result = WSAPoll(poll_fds, (ULONG)count, timeout_ms);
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
            short revents = poll_fds[index].revents;

            entries[index].error = (revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
            entries[index].readable = (revents & (POLLRDNORM | POLLERR | POLLHUP | POLLNVAL)) != 0;
            entries[index].writable = (revents & (POLLWRNORM | POLLERR | POLLHUP | POLLNVAL)) != 0;
        }
        free(poll_fds);
    }
#else
    {
        struct pollfd *poll_fds = (struct pollfd *)calloc(count, sizeof(*poll_fds));

        if (poll_fds == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory polling descriptors");
            return -ENOMEM;
        }
        for (index = 0; index < count; index++) {
            poll_fds[index].fd = entries[index].fd;
            poll_fds[index].events = 0;
            if (entries[index].want_read) {
                poll_fds[index].events |= POLLIN;
            }
            if (entries[index].want_write) {
                poll_fds[index].events |= POLLOUT;
            }
            poll_fds[index].revents = 0;
            entries[index].readable = false;
            entries[index].writable = false;
            entries[index].error = false;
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
            short revents = poll_fds[index].revents;

            entries[index].error = (revents & (POLLERR | POLLHUP | POLLNVAL)) != 0;
            entries[index].readable = (revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) != 0;
            entries[index].writable = (revents & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)) != 0;
        }
        free(poll_fds);
    }
#endif
    return result;
}
