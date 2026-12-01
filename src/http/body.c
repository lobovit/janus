#include "janus/http/body.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum {
    JANUS_HTTP_BODY_LINE_HARD_CAP = 64 * 1024,
};

static int janus_http_body_fail(janus_http_body_decoder_t *decoder, int status, const char *format,
                                ...)
#if defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

static int janus_http_body_fail(janus_http_body_decoder_t *decoder, int status, const char *format,
                                ...) {
    va_list args;

    decoder->state = JANUS_HTTP_BODY_STATE_ERROR;
    decoder->error_status = status;
    decoder->error.code = -status;
    decoder->error.file = __FILE__;
    decoder->error.line = __LINE__;
    decoder->error.message[0] = '\0';

    if (format != NULL) {
        va_start(args, format);
        (void)vsnprintf(decoder->error.message, sizeof(decoder->error.message), format, args);
        va_end(args);
    }
    return -1;
}

static size_t janus_http_body_line_limit(size_t limit) {
    if (limit == JANUS_HTTP_LIMIT_UNLIMITED || limit > JANUS_HTTP_BODY_LINE_HARD_CAP) {
        return JANUS_HTTP_BODY_LINE_HARD_CAP;
    }
    return limit;
}

static bool janus_http_body_is_hex(unsigned char value) {
    return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f') ||
           (value >= 'A' && value <= 'F');
}

static unsigned int janus_http_body_hex_value(unsigned char value) {
    if (value >= '0' && value <= '9') {
        return (unsigned int)(value - '0');
    }
    if (value >= 'a' && value <= 'f') {
        return (unsigned int)(value - 'a') + 10u;
    }
    return (unsigned int)(value - 'A') + 10u;
}

static bool janus_http_body_ascii_equal_ci(const char *left, size_t left_len, const char *right,
                                           size_t right_len) {
    size_t index;

    if (left_len != right_len) {
        return false;
    }
    for (index = 0; index < left_len; index++) {
        unsigned char a = (unsigned char)left[index];
        unsigned char b = (unsigned char)right[index];

        if (a >= 'A' && a <= 'Z') {
            a = (unsigned char)(a + ('a' - 'A'));
        }
        if (b >= 'A' && b <= 'Z') {
            b = (unsigned char)(b + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static bool janus_http_body_trailer_forbidden(const char *name, size_t name_len) {
    static const char *const forbidden[] = {
        "content-length", "transfer-encoding", "host",       "connection", "te", "trailer",
        "upgrade",        "proxy-connection",  "keep-alive",
    };
    size_t index;

    for (index = 0; index < sizeof(forbidden) / sizeof(forbidden[0]); index++) {
        if (janus_http_body_ascii_equal_ci(name, name_len, forbidden[index],
                                           strlen(forbidden[index]))) {
            return true;
        }
    }
    return false;
}

static int janus_http_body_parse_chunk_size(janus_http_body_decoder_t *decoder, const char *line,
                                            size_t line_len) {
    size_t index = 0;
    uint64_t value = 0;

    if (line_len == 0) {
        return janus_http_body_fail(decoder, 400, "empty chunk size");
    }

    while (index < line_len && janus_http_body_is_hex((unsigned char)line[index])) {
        uint64_t digit = (uint64_t)janus_http_body_hex_value((unsigned char)line[index]);

        if (value > (UINT64_MAX - digit) / 16u) {
            return janus_http_body_fail(decoder, 400, "chunk size overflow");
        }
        value = (value * 16u) + digit;
        index++;
    }

    if (index == 0) {
        return janus_http_body_fail(decoder, 400, "invalid chunk size");
    }
    if (index < line_len && line[index] != ';' && line[index] != ' ' && line[index] != '\t') {
        return janus_http_body_fail(decoder, 400, "invalid chunk extension");
    }

    for (; index < line_len; index++) {
        unsigned char byte = (unsigned char)line[index];

        if ((byte < 0x20u && byte != '\t') || byte == 0x7fu) {
            return janus_http_body_fail(decoder, 400, "invalid chunk extension");
        }
    }

    if (value == 0) {
        decoder->state = JANUS_HTTP_BODY_STATE_TRAILERS;
        return 0;
    }

    if (decoder->max_body_bytes != JANUS_HTTP_LIMIT_UNLIMITED) {
        if (decoder->total > (uint64_t)decoder->max_body_bytes ||
            value > (uint64_t)decoder->max_body_bytes - decoder->total) {
            return janus_http_body_fail(decoder, 413, "request body exceeds limit");
        }
    }

    decoder->remaining = value;
    decoder->state = JANUS_HTTP_BODY_STATE_CHUNK_DATA;
    return 0;
}

static int janus_http_body_parse_trailer(janus_http_body_decoder_t *decoder, const char *line,
                                         size_t line_len) {
    const char *colon;
    const char *value;
    size_t name_len;
    size_t value_len;
    int result;

    if (line_len == 0) {
        return 0;
    }
    if (line[0] == ' ' || line[0] == '\t') {
        return janus_http_body_fail(decoder, 400, "obsolete line folding in trailers");
    }

    colon = (const char *)memchr(line, ':', line_len);
    if (colon == NULL) {
        return janus_http_body_fail(decoder, 400, "trailer line without colon");
    }
    name_len = (size_t)(colon - line);
    if (name_len == 0) {
        return janus_http_body_fail(decoder, 400, "empty trailer name");
    }
    if (colon > line && (colon[-1] == ' ' || colon[-1] == '\t')) {
        return janus_http_body_fail(decoder, 400, "whitespace before colon in trailer");
    }
    if (!janus_http_header_name_valid(line, name_len, decoder->trailers.allow_underscore)) {
        return janus_http_body_fail(decoder, 400, "invalid trailer name");
    }
    if (janus_http_body_trailer_forbidden(line, name_len)) {
        return janus_http_body_fail(decoder, 400, "forbidden trailer field");
    }

    value = colon + 1;
    value_len = line_len - name_len - 1u;
    while (value_len > 0 && (*value == ' ' || *value == '\t')) {
        value++;
        value_len--;
    }
    while (value_len > 0 && (value[value_len - 1u] == ' ' || value[value_len - 1u] == '\t')) {
        value_len--;
    }
    if (!janus_http_header_value_valid(value, value_len)) {
        return janus_http_body_fail(decoder, 400, "invalid trailer value");
    }

    if (decoder->max_trailer_bytes != JANUS_HTTP_LIMIT_UNLIMITED) {
        if (decoder->trailer_bytes > decoder->max_trailer_bytes ||
            line_len + 2u > decoder->max_trailer_bytes - decoder->trailer_bytes) {
            return janus_http_body_fail(decoder, 431, "trailer block exceeds limit");
        }
    }
    decoder->trailer_bytes += line_len + 2u;

    decoder->trailer_count++;
    if (decoder->max_trailer_count != JANUS_HTTP_LIMIT_UNLIMITED &&
        decoder->trailer_count > decoder->max_trailer_count) {
        return janus_http_body_fail(decoder, 431, "too many trailer fields");
    }

    if (decoder->pool != NULL) {
        result = janus_http_headers_add(&decoder->trailers, line, name_len, value, value_len);
        if (result != 0) {
            return janus_http_body_fail(decoder, result == -ENOMEM ? 500 : 400,
                                        "failed to store trailer");
        }
    }

    return 0;
}

int janus_http_body_decoder_init(janus_http_body_decoder_t *decoder, enum janus_http_body_mode mode,
                                 uint64_t content_length, const janus_http_limits_t *limits,
                                 janus_pool_t *pool) {
    size_t line_limit;
    size_t capacity;

    if (decoder == NULL || limits == NULL) {
        return -EINVAL;
    }

    memset(decoder, 0, sizeof(*decoder));
    decoder->mode = mode;
    decoder->pool = pool;
    decoder->max_chunk_line = limits->max_chunk_line;
    decoder->max_trailer_bytes = limits->max_trailer_bytes;
    decoder->max_trailer_count = limits->max_trailer_count;
    decoder->max_body_bytes = limits->max_body_bytes;
    janus_http_headers_init(&decoder->trailers, pool);
    decoder->trailers.allow_underscore = limits->allow_underscore_headers;
    janus_error_clear(&decoder->error);

    line_limit = janus_http_body_line_limit(limits->max_chunk_line);
    capacity = line_limit > SIZE_MAX - 2u ? SIZE_MAX : line_limit + 2u;
    if (janus_buffer_init(&decoder->line, capacity) != 0) {
        return -ENOMEM;
    }

    if (mode == JANUS_HTTP_BODY_NONE) {
        decoder->state = JANUS_HTTP_BODY_STATE_DONE;
        return 0;
    }
    if (mode == JANUS_HTTP_BODY_CONTENT_LENGTH) {
        if (limits->max_body_bytes != JANUS_HTTP_LIMIT_UNLIMITED &&
            content_length > (uint64_t)limits->max_body_bytes) {
            (void)janus_http_body_fail(decoder, 413, "request body exceeds limit");
            return -E2BIG;
        }
        decoder->remaining = content_length;
        decoder->state =
            content_length == 0 ? JANUS_HTTP_BODY_STATE_DONE : JANUS_HTTP_BODY_STATE_FIXED;
        return 0;
    }

    decoder->state = JANUS_HTTP_BODY_STATE_CHUNK_SIZE;
    return 0;
}

void janus_http_body_decoder_destroy(janus_http_body_decoder_t *decoder) {
    if (decoder == NULL) {
        return;
    }
    janus_buffer_free(&decoder->line);
}

int janus_http_body_decode(janus_http_body_decoder_t *decoder, const unsigned char *data,
                           size_t length, size_t *consumed, janus_http_body_sink_t sink,
                           void *context) {
    size_t index = 0;

    if (decoder == NULL || consumed == NULL || (data == NULL && length > 0)) {
        return JANUS_HTTP_BODY_ERROR;
    }

    *consumed = 0;

    if (decoder->state == JANUS_HTTP_BODY_STATE_DONE) {
        return JANUS_HTTP_BODY_DONE;
    }
    if (decoder->state == JANUS_HTTP_BODY_STATE_ERROR) {
        return JANUS_HTTP_BODY_ERROR;
    }

    while (index < length) {
        unsigned char byte = data[index];

        if (decoder->state == JANUS_HTTP_BODY_STATE_FIXED) {
            size_t available = length - index;
            size_t take = available;

            if ((uint64_t)take > decoder->remaining) {
                take = (size_t)decoder->remaining;
            }

            if (take > 0 && sink != NULL && sink(context, data + index, take) != 0) {
                (void)janus_http_body_fail(decoder, 500, "body sink failed");
                *consumed = index;
                return JANUS_HTTP_BODY_ERROR;
            }

            index += take;
            decoder->remaining -= (uint64_t)take;
            decoder->total += (uint64_t)take;

            if (decoder->remaining == 0) {
                decoder->state = JANUS_HTTP_BODY_STATE_DONE;
                *consumed = index;
                return JANUS_HTTP_BODY_DONE;
            }
            *consumed = index;
            return JANUS_HTTP_BODY_NEED_MORE;
        }

        if (decoder->state == JANUS_HTTP_BODY_STATE_CHUNK_DATA) {
            size_t available = length - index;
            size_t take = available;

            if ((uint64_t)take > decoder->remaining) {
                take = (size_t)decoder->remaining;
            }

            if (take > 0 && sink != NULL && sink(context, data + index, take) != 0) {
                (void)janus_http_body_fail(decoder, 500, "body sink failed");
                *consumed = index;
                return JANUS_HTTP_BODY_ERROR;
            }

            index += take;
            decoder->remaining -= (uint64_t)take;
            decoder->total += (uint64_t)take;

            if (decoder->remaining > 0) {
                *consumed = index;
                return JANUS_HTTP_BODY_NEED_MORE;
            }
            decoder->state = JANUS_HTTP_BODY_STATE_CHUNK_CRLF;
            continue;
        }

        if (decoder->state == JANUS_HTTP_BODY_STATE_CHUNK_CRLF) {
            if (length - index < 2u) {
                *consumed = index;
                return JANUS_HTTP_BODY_NEED_MORE;
            }
            if (data[index] != '\r' || data[index + 1u] != '\n') {
                (void)janus_http_body_fail(decoder, 400, "chunk data not followed by CRLF");
                *consumed = index;
                return JANUS_HTTP_BODY_ERROR;
            }
            index += 2u;
            decoder->state = JANUS_HTTP_BODY_STATE_CHUNK_SIZE;
            continue;
        }

        if (decoder->pending_cr) {
            size_t line_len;
            const char *line;
            int result;

            if (byte != '\n') {
                (void)janus_http_body_fail(decoder, 400, "bare CR in chunked body");
                *consumed = index;
                return JANUS_HTTP_BODY_ERROR;
            }

            decoder->pending_cr = false;
            line_len = janus_buffer_length(&decoder->line);
            line = (const char *)janus_buffer_data(&decoder->line);

            if (decoder->state == JANUS_HTTP_BODY_STATE_CHUNK_SIZE) {
                result = janus_http_body_parse_chunk_size(decoder, line, line_len);
            } else if (decoder->state == JANUS_HTTP_BODY_STATE_TRAILERS) {
                if (line_len == 0) {
                    decoder->state = JANUS_HTTP_BODY_STATE_DONE;
                    *consumed = index + 1u;
                    return JANUS_HTTP_BODY_DONE;
                }
                result = janus_http_body_parse_trailer(decoder, line, line_len);
            } else {
                result = janus_http_body_fail(decoder, 400, "invalid body decoder state");
            }

            if (result != 0) {
                *consumed = index + 1u;
                return JANUS_HTTP_BODY_ERROR;
            }

            janus_buffer_clear(&decoder->line);
            index++;
            continue;
        }

        if (byte == '\n') {
            (void)janus_http_body_fail(decoder, 400, "bare LF in chunked body");
            *consumed = index;
            return JANUS_HTTP_BODY_ERROR;
        }

        if (byte == '\r') {
            decoder->pending_cr = true;
            index++;
            continue;
        }

        if (janus_buffer_append_byte(&decoder->line, byte) != 0) {
            (void)janus_http_body_fail(decoder, 500, "out of memory buffering chunk line");
            *consumed = index;
            return JANUS_HTTP_BODY_ERROR;
        }

        {
            size_t limit = janus_http_body_line_limit(decoder->max_chunk_line);

            if (janus_buffer_length(&decoder->line) > limit) {
                (void)janus_http_body_fail(decoder, 431, "chunk line too long");
                *consumed = index + 1u;
                return JANUS_HTTP_BODY_ERROR;
            }
        }

        index++;
    }

    *consumed = length;
    return JANUS_HTTP_BODY_NEED_MORE;
}

const janus_http_headers_t *janus_http_body_trailers(const janus_http_body_decoder_t *decoder) {
    return decoder != NULL ? &decoder->trailers : NULL;
}

int janus_http_body_error_status(const janus_http_body_decoder_t *decoder) {
    return decoder != NULL ? decoder->error_status : 0;
}

const janus_error_t *janus_http_body_error(const janus_http_body_decoder_t *decoder) {
    return decoder != NULL ? &decoder->error : NULL;
}
