/*
 * log.h - Structured logging with control-character escaping.
 *
 * Log records must never contain raw CR/LF or NUL bytes from untrusted
 * input, otherwise an attacker can forge log lines. janus_log_write
 * escapes control characters in both text and JSON modes.
 */
#ifndef JANUS_CORE_LOG_H
#define JANUS_CORE_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "janus/platform/thread.h"

enum janus_log_level {
    JANUS_LOG_NONE = 0,
    JANUS_LOG_ERROR,
    JANUS_LOG_WARN,
    JANUS_LOG_INFO,
    JANUS_LOG_DEBUG,
    JANUS_LOG_TRACE,
};

typedef struct janus_logger {
    FILE *out;
    enum janus_log_level level;
    bool json;
    bool owns_out;
    janus_mutex_t mutex;
} janus_logger_t;

/**
 * janus_log_init - Initialize a logger.
 * @log: logger object (must not be NULL).
 * @out: output stream; stderr when NULL.
 * @level: minimum level to emit.
 * @json_output: emit JSON lines instead of text.
 *
 * Return: 0 on success.
 */
int janus_log_init(janus_logger_t *log, FILE *out, enum janus_log_level level, bool json_output);

/**
 * janus_log_destroy - Close owned output, if any.
 * @log: logger object (may be NULL).
 */
void janus_log_destroy(janus_logger_t *log);

void janus_log_set_level(janus_logger_t *log, enum janus_log_level level);
const char *janus_log_level_name(enum janus_log_level level);

/**
 * janus_log_write - Emit a log record.
 * @log: logger object.
 * @level: record level.
 * @module: short module name.
 * @format: printf-style format.
 *
 * Thread-safe: no (the stream and logger are not synchronized).
 */
void janus_log_write(janus_logger_t *log, enum janus_log_level level, const char *module,
                     const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 4, 5)))
#endif
    ;

#define JANUS_LOG_ERROR(log, module, ...)                                                          \
    janus_log_write((log), JANUS_LOG_ERROR, (module), __VA_ARGS__)
#define JANUS_LOG_WARN(log, module, ...)                                                           \
    janus_log_write((log), JANUS_LOG_WARN, (module), __VA_ARGS__)
#define JANUS_LOG_INFO(log, module, ...)                                                           \
    janus_log_write((log), JANUS_LOG_INFO, (module), __VA_ARGS__)
#define JANUS_LOG_DEBUG(log, module, ...)                                                          \
    janus_log_write((log), JANUS_LOG_DEBUG, (module), __VA_ARGS__)
#define JANUS_LOG_TRACE(log, module, ...)                                                          \
    janus_log_write((log), JANUS_LOG_TRACE, (module), __VA_ARGS__)

#endif /* JANUS_CORE_LOG_H */
