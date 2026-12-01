/*
 * error.h - Error context and errno formatting.
 *
 * Janus uses the negative errno convention: 0 means success and any
 * negative value is a failure code. A janus_error_t carries the failure
 * code plus the source location and a human-readable message, so callers
 * can propagate context without losing the original cause.
 */
#ifndef JANUS_CORE_ERROR_H
#define JANUS_CORE_ERROR_H

#include <errno.h>
#include <stddef.h>

#define JANUS_ERROR_MESSAGE_CAP 192
#define JANUS_ERROR_CODE_NONE 0

typedef struct janus_error {
    int code;
    const char *file;
    int line;
    char message[JANUS_ERROR_MESSAGE_CAP];
} janus_error_t;

/**
 * janus_error_clear - Reset an error object to the empty state.
 * @err: error object (may be NULL).
 */
void janus_error_clear(janus_error_t *err);

/**
 * janus_error_set - Record a failure with source location and message.
 * @err: error object (may be NULL).
 * @code: negative errno value, or 0 to clear.
 * @file: source file (normally __FILE__).
 * @line: source line (normally __LINE__).
 * @format: printf-style message format.
 *
 * Thread-safe: yes (operates only on @err).
 */
void janus_error_set(janus_error_t *err, int code, const char *file, int line, const char *format,
                     ...)
#if defined(__clang__)
    __attribute__((format(printf, 5, 6)))
#endif
    ;

#define JANUS_ERROR_SET(err, code, ...)                                                            \
    janus_error_set((err), (code), __FILE__, __LINE__, __VA_ARGS__)
#define JANUS_ERROR_SET_NOMSG(err, code)                                                           \
    janus_error_set((err), (code), __FILE__, __LINE__, "%s", "")

int janus_error_code(const janus_error_t *err);
const char *janus_error_message(const janus_error_t *err);
const char *janus_error_file(const janus_error_t *err);
int janus_error_line(const janus_error_t *err);

/**
 * janus_error_format - Render an error with location and code.
 * @err: error object (may be NULL).
 * @buf: destination buffer.
 * @cap: destination capacity; always NUL-terminated when cap > 0.
 */
void janus_error_format(const janus_error_t *err, char *buf, size_t cap);

/**
 * janus_errno_last - Read the current errno as a negative value.
 *
 * Return: -errno when errno is set, otherwise -EIO.
 */
int janus_errno_last(void);

/**
 * janus_strerror - Format a negative errno into @buf.
 * @neg_errno: negative or positive errno value.
 * @buf: destination buffer.
 * @cap: destination capacity.
 *
 * Return: @buf.
 */
const char *janus_strerror(int neg_errno, char *buf, size_t cap);

#endif /* JANUS_CORE_ERROR_H */
