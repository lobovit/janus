#include "janus/core/log.h"

#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

enum {
    JANUS_LOG_TIMESTAMP_CAP = 40,
    JANUS_LOG_RAW_CAP = 1024,
    JANUS_LOG_ESCAPED_CAP = 2048,
    JANUS_LOG_MODULE_CAP = 128,
};

static void janus_log_timestamp(char *buf, size_t cap) {
    struct timespec now;
    struct tm value;

    if (buf == NULL || cap == 0) {
        return;
    }

    if (timespec_get(&now, TIME_UTC) != TIME_UTC) {
        (void)snprintf(buf, cap, "0000-00-00T00:00:00.000Z");
        return;
    }

#if defined(_WIN32)
    if (gmtime_s(&value, &now.tv_sec) != 0) {
        (void)snprintf(buf, cap, "0000-00-00T00:00:00.000Z");
        return;
    }
#else
    if (gmtime_r(&now.tv_sec, &value) == NULL) {
        (void)snprintf(buf, cap, "0000-00-00T00:00:00.000Z");
        return;
    }
#endif

    {
        char base[32];
        long millis;

        if (strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &value) == 0) {
            (void)snprintf(buf, cap, "0000-00-00T00:00:00.000Z");
            return;
        }

        millis = now.tv_nsec / 1000000L;
        (void)snprintf(buf, cap, "%s.%03ldZ", base, millis);
    }
}

static void janus_log_escape(const char *src, size_t src_len, char *dst, size_t cap, bool json) {
    size_t out = 0;
    size_t i;

    if (dst == NULL || cap == 0) {
        return;
    }

    for (i = 0; i < src_len; i++) {
        unsigned char ch = (unsigned char)src[i];

        if (ch == '\n' || ch == '\r' || ch == '\t') {
            char escaped = 't';

            if (out + 2 >= cap) {
                break;
            }
            if (ch == '\n') {
                escaped = 'n';
            } else if (ch == '\r') {
                escaped = 'r';
            }
            dst[out++] = '\\';
            dst[out++] = escaped;
        } else if (json && (ch == '"' || ch == '\\')) {
            if (out + 2 >= cap) {
                break;
            }
            dst[out++] = '\\';
            dst[out++] = (char)ch;
        } else if (ch < 0x20u || ch == 0x7fu) {
            int written;
            if (out + 4 >= cap) {
                break;
            }
            written = snprintf(dst + out, cap - out, "\\x%02x", (unsigned int)ch);
            if (written <= 0) {
                break;
            }
            out += (size_t)written;
        } else {
            if (out + 1 >= cap) {
                break;
            }
            dst[out++] = (char)ch;
        }
    }

    dst[out] = '\0';
}

int janus_log_init(janus_logger_t *log, FILE *out, enum janus_log_level level, bool json_output) {
    if (log == NULL) {
        return -EINVAL;
    }

    {
        int result = janus_mutex_init(&log->mutex);

        if (result != 0) {
            return result;
        }
    }

    log->out = out != NULL ? out : stderr;
    log->level = level;
    log->json = json_output;
    log->owns_out = false;
    return 0;
}

void janus_log_destroy(janus_logger_t *log) {
    if (log == NULL) {
        return;
    }

    if (log->owns_out && log->out != NULL) {
        (void)fclose(log->out);
    }
    log->out = NULL;
    log->owns_out = false;
    janus_mutex_destroy(&log->mutex);
}

void janus_log_set_level(janus_logger_t *log, enum janus_log_level level) {
    if (log != NULL) {
        janus_mutex_lock(&log->mutex);
        log->level = level;
        janus_mutex_unlock(&log->mutex);
    }
}

const char *janus_log_level_name(enum janus_log_level level) {
    switch (level) {
        case JANUS_LOG_ERROR:
            return "ERROR";
        case JANUS_LOG_WARN:
            return "WARN";
        case JANUS_LOG_INFO:
            return "INFO";
        case JANUS_LOG_DEBUG:
            return "DEBUG";
        case JANUS_LOG_TRACE:
            return "TRACE";
        case JANUS_LOG_NONE:
        default:
            return "NONE";
    }
}

void janus_log_write(janus_logger_t *log, enum janus_log_level level, const char *module,
                     const char *format, ...) {
    char raw[JANUS_LOG_RAW_CAP];
    char escaped[JANUS_LOG_ESCAPED_CAP];
    char module_escaped[JANUS_LOG_MODULE_CAP];
    char timestamp[JANUS_LOG_TIMESTAMP_CAP];
    const char *module_name;
    va_list args;
    int written;

    if (log == NULL || log->out == NULL) {
        return;
    }

    janus_mutex_lock(&log->mutex);

    if (log->level == JANUS_LOG_NONE || level == JANUS_LOG_NONE || format == NULL ||
        (int)level > (int)log->level) {
        janus_mutex_unlock(&log->mutex);
        return;
    }

    raw[0] = '\0';
    va_start(args, format);
    written = vsnprintf(raw, sizeof(raw), format, args);
    va_end(args);

    if (written < 0) {
        raw[0] = '\0';
    }

    module_name = module != NULL ? module : "janus";
    janus_log_timestamp(timestamp, sizeof(timestamp));
    janus_log_escape(raw, strlen(raw), escaped, sizeof(escaped), log->json);
    janus_log_escape(module_name, strlen(module_name), module_escaped, sizeof(module_escaped),
                     log->json);

    if (log->json) {
        (void)fprintf(log->out,
                      "{\"time\":\"%s\",\"level\":\"%s\",\"module\":\"%s\",\"msg\":\"%s\"}\n",
                      timestamp, janus_log_level_name(level), module_escaped, escaped);
    } else {
        (void)fprintf(log->out, "%s [%-5s] %s: %s\n", timestamp, janus_log_level_name(level),
                      module_escaped, escaped);
    }

    (void)fflush(log->out);
    janus_mutex_unlock(&log->mutex);
}
