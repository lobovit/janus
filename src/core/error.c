#include "janus/core/error.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void janus_error_clear(janus_error_t *err) {
    if (err == NULL) {
        return;
    }
    err->code = JANUS_ERROR_CODE_NONE;
    err->file = NULL;
    err->line = 0;
    err->message[0] = '\0';
}

void janus_error_set(janus_error_t *err, int code, const char *file, int line, const char *format,
                     ...) {
    va_list args;

    if (err == NULL) {
        return;
    }

    err->code = code;
    err->file = file;
    err->line = line;
    err->message[0] = '\0';

    if (format == NULL) {
        return;
    }

    va_start(args, format);
    (void)vsnprintf(err->message, sizeof(err->message), format, args);
    va_end(args);
}

int janus_error_code(const janus_error_t *err) {
    return err != NULL ? err->code : JANUS_ERROR_CODE_NONE;
}

const char *janus_error_message(const janus_error_t *err) {
    return err != NULL ? err->message : "";
}

const char *janus_error_file(const janus_error_t *err) {
    return err != NULL ? err->file : NULL;
}

int janus_error_line(const janus_error_t *err) {
    return err != NULL ? err->line : 0;
}

void janus_error_format(const janus_error_t *err, char *buf, size_t cap) {
    const char *message;

    if (buf == NULL || cap == 0) {
        return;
    }

    if (err == NULL) {
        buf[0] = '\0';
        return;
    }

    message = err->message[0] != '\0' ? err->message : "error";

    if (err->file != NULL && err->line > 0) {
        (void)snprintf(buf, cap, "%s (%s:%d, code %d)", message, err->file, err->line, err->code);
    } else if (err->code != JANUS_ERROR_CODE_NONE) {
        (void)snprintf(buf, cap, "%s (code %d)", message, err->code);
    } else {
        (void)snprintf(buf, cap, "%s", message);
    }
}

int janus_errno_last(void) {
    int saved = errno;

    if (saved == 0) {
        return -EIO;
    }
    return -saved;
}

const char *janus_strerror(int neg_errno, char *buf, size_t cap) {
    int code;

    if (buf == NULL || cap == 0) {
        return "";
    }

    if (neg_errno >= 0) {
        code = neg_errno;
    } else if (neg_errno == INT_MIN) {
        code = EIO;
    } else {
        code = -neg_errno;
    }

    if (code == 0) {
        (void)snprintf(buf, cap, "no error");
        return buf;
    }

#if defined(_MSC_VER)
    if (strerror_s(buf, cap, code) != 0) {
        (void)snprintf(buf, cap, "errno %d", code);
    }
#else
    {
        const char *message = strerror(code);
        if (message != NULL) {
            (void)snprintf(buf, cap, "%s", message);
        } else {
            (void)snprintf(buf, cap, "errno %d", code);
        }
    }
#endif

    return buf;
}
