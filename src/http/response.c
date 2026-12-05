#include "janus/http/response.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "janus/http/status.h"

static bool janus_http_response_name_is_framing(const char *name, size_t name_len) {
    static const char *const framing[] = {
        "content-length",
        "transfer-encoding",
        "connection",
    };
    size_t index;

    for (index = 0; index < sizeof(framing) / sizeof(framing[0]); index++) {
        if (janus_http_header_name_equals(name, name_len, framing[index])) {
            return true;
        }
    }
    return false;
}

static int janus_http_response_append(janus_buffer_t *output, const char *data, size_t length) {
    return janus_buffer_append(output, data, length);
}

static int janus_http_response_append_format(janus_buffer_t *output, const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

static int janus_http_response_append_format(janus_buffer_t *output, const char *format, ...) {
    char buffer[256];
    va_list args;
    int written;

    va_start(args, format);
    written = vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);

    if (written < 0 || (size_t)written >= sizeof(buffer)) {
        return -EOVERFLOW;
    }
    return janus_buffer_append(output, buffer, (size_t)written);
}

static bool janus_http_response_no_body(const janus_http_response_t *response) {
    return response->head_only || response->status == 204 || response->status == 304;
}

int janus_http_response_init(janus_http_response_t *response, janus_buffer_t *output,
                             janus_pool_t *pool, enum janus_http_version version, bool keep_alive,
                             bool head_only) {
    if (response == NULL || output == NULL || pool == NULL) {
        return -EINVAL;
    }

    memset(response, 0, sizeof(*response));
    response->status = 200;
    response->version = version;
    response->keep_alive = keep_alive;
    response->head_only = head_only;
    response->output = output;
    response->pool = pool;
    janus_http_headers_init(&response->headers, pool);
    janus_http_headers_init(&response->trailers, pool);
    return 0;
}

void janus_http_response_reset(janus_http_response_t *response) {
    if (response == NULL) {
        return;
    }

    response->status = 200;
    response->headers_sent = false;
    response->chunked = false;
    response->has_content_length = false;
    response->content_length = 0;
    response->body_written = 0;
    janus_http_headers_clear(&response->headers);
    janus_http_headers_clear(&response->trailers);
}

int janus_http_response_set_status(janus_http_response_t *response, int status) {
    if (response == NULL || response->headers_sent) {
        return -EINVAL;
    }
    if (!janus_http_status_is_valid(status) || janus_http_status_is_informational(status)) {
        return -EINVAL;
    }
    response->status = status;
    return 0;
}

int janus_http_response_add_header(janus_http_response_t *response, const char *name,
                                   size_t name_len, const char *value, size_t value_len) {
    if (response == NULL || response->headers_sent) {
        return -EINVAL;
    }
    if (janus_http_response_name_is_framing(name, name_len)) {
        return -EINVAL;
    }
    return janus_http_headers_add(&response->headers, name, name_len, value, value_len);
}

int janus_http_response_set_content_length(janus_http_response_t *response, uint64_t length) {
    if (response == NULL || response->headers_sent || response->chunked) {
        return -EINVAL;
    }
    response->has_content_length = true;
    response->content_length = length;
    return 0;
}

int janus_http_response_use_chunked(janus_http_response_t *response) {
    if (response == NULL || response->headers_sent || response->has_content_length) {
        return -EINVAL;
    }
    if (response->version == JANUS_HTTP_VERSION_10) {
        return -EINVAL;
    }
    response->chunked = true;
    return 0;
}

int janus_http_response_add_trailer(janus_http_response_t *response, const char *name,
                                    size_t name_len, const char *value, size_t value_len) {
    if (response == NULL || !response->headers_sent || !response->chunked) {
        return -EINVAL;
    }
    return janus_http_headers_add(&response->trailers, name, name_len, value, value_len);
}
int janus_http_response_send_headers(janus_http_response_t *response) {
    const janus_http_header_t *header;
    bool no_body;
    int result;

    if (response == NULL || response->output == NULL || response->headers_sent) {
        return -EINVAL;
    }
    if (!janus_http_status_is_valid(response->status) ||
        janus_http_status_is_informational(response->status)) {
        return -EINVAL;
    }
    if (response->has_content_length && response->chunked) {
        return -EINVAL;
    }

    no_body = janus_http_response_no_body(response);

    if (no_body) {
        response->chunked = false;
        if (response->status == 204) {
            response->has_content_length = false;
        }
    } else if (!response->has_content_length) {
        if (response->chunked) {
            if (response->version == JANUS_HTTP_VERSION_10) {
                return -EINVAL;
            }
        } else {
            response->keep_alive = false;
        }
    }

    response->headers_sent = true;

    result = janus_http_response_append_format(
        response->output, "%s %d %s\r\n", janus_http_version_string(response->version),
        response->status, janus_http_status_reason(response->status));
    if (result != 0) {
        return result;
    }

    if (response->has_content_length) {
        result = janus_http_response_append_format(response->output, "Content-Length: %llu\r\n",
                                                   (unsigned long long)response->content_length);
        if (result != 0) {
            return result;
        }
    } else if (response->chunked) {
        result = janus_http_response_append(response->output, "Transfer-Encoding: chunked\r\n",
                                            sizeof("Transfer-Encoding: chunked\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    }

    if (!response->keep_alive) {
        result = janus_http_response_append(response->output, "Connection: close\r\n",
                                            sizeof("Connection: close\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    } else if (response->version == JANUS_HTTP_VERSION_10) {
        result = janus_http_response_append(response->output, "Connection: keep-alive\r\n",
                                            sizeof("Connection: keep-alive\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    }

    for (header = response->headers.head; header != NULL; header = header->next) {
        if (!janus_http_header_name_valid(header->name, header->name_len, false) ||
            !janus_http_header_value_valid(header->value, header->value_len)) {
            return -EINVAL;
        }
        result = janus_http_response_append(response->output, header->name, header->name_len);
        if (result != 0) {
            return result;
        }
        result = janus_http_response_append(response->output, ": ", sizeof(": ") - 1u);
        if (result != 0) {
            return result;
        }
        result = janus_http_response_append(response->output, header->value, header->value_len);
        if (result != 0) {
            return result;
        }
        result = janus_http_response_append(response->output, "\r\n", sizeof("\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    }

    return janus_http_response_append(response->output, "\r\n", sizeof("\r\n") - 1u);
}

int janus_http_response_write(janus_http_response_t *response, const void *data, size_t length) {
    int result;

    if (response == NULL || response->output == NULL || !response->headers_sent) {
        return -EINVAL;
    }
    if (length == 0) {
        return 0;
    }
    if (data == NULL) {
        return -EINVAL;
    }
    if (janus_http_response_no_body(response)) {
        return 0;
    }

    if (response->chunked) {
        result = janus_http_response_append_format(response->output, "%llx\r\n",
                                                   (unsigned long long)length);
        if (result != 0) {
            return result;
        }
        result = janus_http_response_append(response->output, (const char *)data, length);
        if (result != 0) {
            return result;
        }
        result = janus_http_response_append(response->output, "\r\n", sizeof("\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    } else {
        if (response->has_content_length) {
            if (response->body_written > response->content_length ||
                (uint64_t)length > response->content_length - response->body_written) {
                return -EINVAL;
            }
        }
        result = janus_http_response_append(response->output, (const char *)data, length);
        if (result != 0) {
            return result;
        }
    }

    response->body_written += (uint64_t)length;
    return 0;
}

int janus_http_response_end(janus_http_response_t *response) {
    if (response == NULL || response->output == NULL || !response->headers_sent) {
        return -EINVAL;
    }
    if (janus_http_response_no_body(response)) {
        return 0;
    }

    if (response->chunked) {
        const janus_http_header_t *trailer;
        int result = janus_http_response_append(response->output, "0\r\n", sizeof("0\r\n") - 1u);

        if (result != 0) {
            return result;
        }
        for (trailer = response->trailers.head; trailer != NULL; trailer = trailer->next) {
            if (!janus_http_header_name_valid(trailer->name, trailer->name_len, false) ||
                !janus_http_header_value_valid(trailer->value, trailer->value_len)) {
                return -EINVAL;
            }
            result = janus_http_response_append(response->output, trailer->name, trailer->name_len);
            if (result == 0) {
                result = janus_http_response_append(response->output, ": ", 2);
            }
            if (result == 0) {
                result = janus_http_response_append(response->output, trailer->value,
                                                    trailer->value_len);
            }
            if (result == 0) {
                result = janus_http_response_append(response->output, "\r\n", 2);
            }
            if (result != 0) {
                return result;
            }
        }
        return janus_http_response_append(response->output, "\r\n", 2);
    }
    if (response->has_content_length && response->body_written != response->content_length) {
        return -EINVAL;
    }
    return 0;
}

int janus_http_build_error_response(janus_buffer_t *output, int status,
                                    enum janus_http_version version, bool keep_alive,
                                    bool head_only) {
    char body[128];
    int body_length;
    int result;

    if (output == NULL || !janus_http_status_is_valid(status) ||
        !janus_http_status_is_error(status)) {
        return -EINVAL;
    }

    body_length = snprintf(body, sizeof(body), "%d %s\n", status, janus_http_status_reason(status));
    if (body_length < 0 || (size_t)body_length >= sizeof(body)) {
        return -EOVERFLOW;
    }

    result = janus_http_response_append_format(output, "%s %d %s\r\n",
                                               janus_http_version_string(version), status,
                                               janus_http_status_reason(status));
    if (result != 0) {
        return result;
    }
    result = janus_http_response_append(output, "Content-Type: text/plain; charset=utf-8\r\n",
                                        sizeof("Content-Type: text/plain; charset=utf-8\r\n") - 1u);
    if (result != 0) {
        return result;
    }
    result = janus_http_response_append_format(output, "Content-Length: %d\r\n", body_length);
    if (result != 0) {
        return result;
    }
    if (!keep_alive) {
        result = janus_http_response_append(output, "Connection: close\r\n",
                                            sizeof("Connection: close\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    } else if (version == JANUS_HTTP_VERSION_10) {
        result = janus_http_response_append(output, "Connection: keep-alive\r\n",
                                            sizeof("Connection: keep-alive\r\n") - 1u);
        if (result != 0) {
            return result;
        }
    }
    result = janus_http_response_append(output, "\r\n", sizeof("\r\n") - 1u);
    if (result != 0) {
        return result;
    }
    if (!head_only) {
        result = janus_http_response_append(output, body, (size_t)body_length);
        if (result != 0) {
            return result;
        }
    }
    return 0;
}
