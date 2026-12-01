#include "janus/http/proxy.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "janus/http/body.h"
#include "janus/http/headers.h"
#include "janus/http/limits.h"
#include "janus/http/method.h"
#include "janus/http/response.h"
#include "janus/platform/net.h"

enum {
    JANUS_PROXY_MAX_HEADER_BYTES = 65536,
    JANUS_PROXY_READ_CHUNK = 8192,
    JANUS_PROXY_IO_TIMEOUT_MS = 30000,
};

static atomic_uint janus_proxy_round_robin;

typedef struct janus_proxy_response_meta {
    int status;
    enum janus_http_version upstream_version;
    janus_http_headers_t headers;
    bool has_content_length;
    uint64_t content_length;
    bool chunked;
} janus_proxy_response_meta_t;

typedef struct janus_proxy_sink {
    janus_http_response_t *response;
    janus_buffer_t *output;
    janus_io_t *client_io;
    janus_error_t *error;
} janus_proxy_sink_t;

static bool janus_proxy_header_skip(const char *name, size_t name_len) {
    static const char *const skipped[] = {
        "connection",
        "keep-alive",
        "proxy-connection",
        "proxy-authenticate",
        "proxy-authorization",
        "te",
        "trailer",
        "transfer-encoding",
        "upgrade",
        "alt-svc",
        "content-length",
        "host",
        "expect",
        "x-forwarded-for",
        "x-forwarded-proto",
        "x-forwarded-host",
        "forwarded",
    };
    size_t index;

    for (index = 0; index < sizeof(skipped) / sizeof(skipped[0]); index++) {
        if (janus_http_header_name_equals(name, name_len, skipped[index])) {
            return true;
        }
    }
    return false;
}
static bool janus_proxy_nominated(const janus_http_headers_t *headers, const char *name,
                                  size_t name_len) {
    const janus_http_header_t *header;

    (void)name_len;

    for (header = headers->head; header != NULL; header = header->next) {
        if (janus_http_header_name_equals(header->name, header->name_len, "connection") &&
            janus_http_token_list_contains(header->value, header->value_len, name)) {
            return true;
        }
    }
    return false;
}

static bool janus_proxy_parse_u64(const char *text, size_t length, uint64_t *out) {
    uint64_t value = 0;
    size_t index;

    if (length == 0) {
        return false;
    }
    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)text[index];
        uint64_t digit;

        if (byte < '0' || byte > '9') {
            return false;
        }
        digit = (uint64_t)(byte - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = (value * 10u) + digit;
    }
    *out = value;
    return true;
}

static bool janus_proxy_ascii_equal_ci(const char *left, size_t left_len, const char *right,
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

static int janus_proxy_read_more(janus_io_t *io, janus_buffer_t *input, bool *eof,
                                 janus_error_t *error) {
    unsigned char scratch[JANUS_PROXY_READ_CHUNK];
    size_t bytes_read = 0;
    int result;

    *eof = false;
    result = janus_io_read(io, scratch, sizeof(scratch), &bytes_read);
    if (result == 0) {
        if (bytes_read == 0) {
            *eof = true;
            return 0;
        }
        if (janus_buffer_append(input, scratch, bytes_read) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering upstream response");
            return -ENOMEM;
        }
        return 0;
    }
    if (result == -EAGAIN || result == -ETIMEDOUT) {
        JANUS_ERROR_SET(error, -ETIMEDOUT, "upstream read timed out");
        return -ETIMEDOUT;
    }
    JANUS_ERROR_SET(error, result, "upstream read failed");
    return result;
}

static size_t janus_proxy_find_header_end(const unsigned char *data, size_t length) {
    size_t index;

    if (data == NULL || length < 4u) {
        return SIZE_MAX;
    }
    for (index = 0; index + 3u < length; index++) {
        if (data[index] == '\r' && data[index + 1u] == '\n' && data[index + 2u] == '\r' &&
            data[index + 3u] == '\n') {
            return index;
        }
    }
    return SIZE_MAX;
}

static int janus_proxy_parse_status_line(const char *line, size_t line_len,
                                         janus_proxy_response_meta_t *meta) {
    size_t index = 9;
    int status;

    if (line_len < 12u) {
        return -EINVAL;
    }
    if (memcmp(line, "HTTP/1.1", 8) == 0) {
        meta->upstream_version = JANUS_HTTP_VERSION_11;
    } else if (memcmp(line, "HTTP/1.0", 8) == 0) {
        meta->upstream_version = JANUS_HTTP_VERSION_10;
    } else {
        return -EINVAL;
    }
    if (line[8] != ' ') {
        return -EINVAL;
    }
    if (line[index] < '0' || line[index] > '9' || line[index + 1u] < '0' ||
        line[index + 1u] > '9' || line[index + 2u] < '0' || line[index + 2u] > '9') {
        return -EINVAL;
    }
    status = (int)(line[index] - '0') * 100 + (int)(line[index + 1u] - '0') * 10 +
             (int)(line[index + 2u] - '0');
    if (status < 200 || status > 599) {
        return -EINVAL;
    }
    if (line_len > 12u && line[12] != ' ') {
        return -EINVAL;
    }
    meta->status = status;
    return 0;
}

static int janus_proxy_parse_headers(janus_pool_t *pool, const unsigned char *data,
                                     size_t header_end, janus_proxy_response_meta_t *meta,
                                     janus_error_t *error) {
    size_t position = 0;
    bool has_transfer_encoding = false;
    bool have_status = false;

    memset(meta, 0, sizeof(*meta));
    janus_http_headers_init(&meta->headers, pool);

    while (position < header_end) {
        const unsigned char *cr =
            (const unsigned char *)memchr(data + position, '\r', header_end - position);
        size_t line_len;
        const char *line = (const char *)data + position;

        if (cr == NULL) {
            line_len = header_end - position;
            position = header_end;
        } else {
            size_t cr_index = (size_t)(cr - data);

            if (cr_index + 1u >= header_end || data[cr_index + 1u] != '\n') {
                JANUS_ERROR_SET(error, -EIO, "malformed upstream line ending");
                return -EIO;
            }
            line_len = cr_index - position;
            position = cr_index + 2u;
        }

        if (!have_status) {
            if (janus_proxy_parse_status_line(line, line_len, meta) != 0) {
                JANUS_ERROR_SET(error, -EIO, "invalid upstream status line");
                return -EIO;
            }
            have_status = true;
            continue;
        }

        if (line_len == 0) {
            continue;
        }
        if (line[0] == ' ' || line[0] == '\t') {
            JANUS_ERROR_SET(error, -EIO, "obsolete upstream line folding");
            return -EIO;
        }

        {
            const char *colon = (const char *)memchr(line, ':', line_len);
            size_t name_len;
            const char *value;
            size_t value_len;

            if (colon == NULL) {
                JANUS_ERROR_SET(error, -EIO, "upstream header without colon");
                return -EIO;
            }
            name_len = (size_t)(colon - line);
            if (name_len == 0) {
                JANUS_ERROR_SET(error, -EIO, "empty upstream header name");
                return -EIO;
            }
            if (colon > line && (colon[-1] == ' ' || colon[-1] == '\t')) {
                JANUS_ERROR_SET(error, -EIO, "whitespace before upstream colon");
                return -EIO;
            }
            if (!janus_http_header_name_valid(line, name_len, false)) {
                JANUS_ERROR_SET(error, -EIO, "invalid upstream header name");
                return -EIO;
            }

            value = colon + 1;
            value_len = line_len - name_len - 1u;
            while (value_len > 0 && (*value == ' ' || *value == '\t')) {
                value++;
                value_len--;
            }
            while (value_len > 0 &&
                   (value[value_len - 1u] == ' ' || value[value_len - 1u] == '\t')) {
                value_len--;
            }
            if (!janus_http_header_value_valid(value, value_len)) {
                JANUS_ERROR_SET(error, -EIO, "invalid upstream header value");
                return -EIO;
            }

            if (janus_http_header_name_equals(line, name_len, "content-length")) {
                uint64_t content_length;

                if (meta->has_content_length) {
                    JANUS_ERROR_SET(error, -EIO, "duplicate upstream Content-Length");
                    return -EIO;
                }
                if (!janus_proxy_parse_u64(value, value_len, &content_length)) {
                    JANUS_ERROR_SET(error, -EIO, "invalid upstream Content-Length");
                    return -EIO;
                }
                meta->has_content_length = true;
                meta->content_length = content_length;
            } else if (janus_http_header_name_equals(line, name_len, "transfer-encoding")) {
                if (has_transfer_encoding) {
                    JANUS_ERROR_SET(error, -EIO, "duplicate upstream Transfer-Encoding");
                    return -EIO;
                }
                if (!janus_proxy_ascii_equal_ci(value, value_len, "chunked", 7)) {
                    JANUS_ERROR_SET(error, -EIO, "unsupported upstream Transfer-Encoding");
                    return -EIO;
                }
                has_transfer_encoding = true;
                meta->chunked = true;
            }

            if (janus_http_headers_add(&meta->headers, line, name_len, value, value_len) != 0) {
                JANUS_ERROR_SET(error, -ENOMEM, "out of memory storing upstream header");
                return -ENOMEM;
            }
        }
    }

    if (!have_status) {
        JANUS_ERROR_SET(error, -EIO, "missing upstream status line");
        return -EIO;
    }
    if (meta->has_content_length && meta->chunked) {
        JANUS_ERROR_SET(error, -EIO,
                        "upstream Content-Length and Transfer-Encoding are mutually exclusive");
        return -EIO;
    }
    return 0;
}

static int janus_proxy_read_headers(janus_io_t *io, janus_buffer_t *input, janus_pool_t *pool,
                                    janus_proxy_response_meta_t *meta, janus_error_t *error) {
    for (;;) {
        const unsigned char *data = janus_buffer_const_data(input);
        size_t length = janus_buffer_length(input);
        size_t header_end = janus_proxy_find_header_end(data, length);

        if (header_end != SIZE_MAX) {
            int result = janus_proxy_parse_headers(pool, data, header_end, meta, error);
            if (result != 0) {
                return result;
            }
            janus_buffer_consume(input, header_end + 4u);
            return 0;
        }

        if (length > JANUS_PROXY_MAX_HEADER_BYTES) {
            JANUS_ERROR_SET(error, -E2BIG, "upstream response header block too large");
            return -E2BIG;
        }

        {
            bool eof = false;
            int result = janus_proxy_read_more(io, input, &eof, error);

            if (result != 0) {
                return result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream closed before response headers");
                return -EIO;
            }
        }
    }
}

static int janus_proxy_flush_client(janus_io_t *client_io, janus_buffer_t *output,
                                    janus_error_t *error) {
    const unsigned char *data = janus_buffer_const_data(output);
    size_t length = janus_buffer_length(output);
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(client_io, data + offset, length - offset, &written);

        if (result == 0 && written > 0) {
            offset += written;
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            JANUS_ERROR_SET(error, -ETIMEDOUT, "client write timed out");
            return -ETIMEDOUT;
        }
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "client write failed");
            return result;
        }
        JANUS_ERROR_SET(error, -EIO, "client write made no progress");
        return -EIO;
    }

    janus_buffer_clear(output);
    return 0;
}

static int janus_proxy_stream_sink(void *context, const unsigned char *data, size_t length) {
    janus_proxy_sink_t *sink = (janus_proxy_sink_t *)context;

    if (janus_http_response_write(sink->response, data, length) != 0) {
        JANUS_ERROR_SET(sink->error, -EIO, "failed to write client response body");
        return -1;
    }
    return janus_proxy_flush_client(sink->client_io, sink->output, sink->error) == 0 ? 0 : -1;
}

static int janus_proxy_begin_client_response(const janus_http_request_t *request,
                                             const janus_proxy_response_meta_t *meta,
                                             janus_io_t *client_io, janus_pool_t *pool,
                                             janus_buffer_t *output,
                                             janus_http_response_t *response, bool *started_out,
                                             janus_error_t *error) {
    const janus_http_header_t *header;
    bool head_only = request->method == JANUS_HTTP_METHOD_HEAD;
    bool no_body_status = meta->status == 204 || meta->status == 304;
    int result;

    janus_buffer_clear(output);
    result = janus_http_response_init(response, output, pool, request->version, request->keep_alive,
                                      head_only);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to initialize client response");
        return result;
    }
    if (janus_http_response_set_status(response, meta->status) != 0) {
        JANUS_ERROR_SET(error, -EIO, "invalid client response status");
        return -EIO;
    }

    for (header = meta->headers.head; header != NULL; header = header->next) {
        if (janus_proxy_header_skip(header->name, header->name_len) ||
            janus_proxy_nominated(&meta->headers, header->name, header->name_len)) {
            continue;
        }
        if (janus_http_response_add_header(response, header->name, header->name_len, header->value,
                                           header->value_len) != 0) {
            JANUS_ERROR_SET(error, -EIO, "failed to copy upstream header");
            return -EIO;
        }
    }

    if (!no_body_status) {
        if (head_only) {
            if (meta->has_content_length) {
                (void)janus_http_response_set_content_length(response, meta->content_length);
            }
        } else if (meta->has_content_length) {
            (void)janus_http_response_set_content_length(response, meta->content_length);
        } else if (request->version == JANUS_HTTP_VERSION_11) {
            (void)janus_http_response_use_chunked(response);
        }
    }

    if (janus_http_response_send_headers(response) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to write client response headers");
        return -EIO;
    }
    if (janus_proxy_flush_client(client_io, output, error) != 0) {
        *started_out = true;
        return -EIO;
    }
    *started_out = true;
    return 0;
}

static int janus_proxy_stream_fixed(janus_io_t *upstream_io, janus_buffer_t *input,
                                    uint64_t remaining, janus_http_response_t *response,
                                    janus_buffer_t *output, janus_io_t *client_io,
                                    janus_error_t *error) {
    while (remaining > 0) {
        size_t length = janus_buffer_length(input);

        if (length == 0) {
            bool eof = false;
            int result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (result != 0) {
                return result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream body truncated");
                return -EIO;
            }
            continue;
        }

        {
            const unsigned char *data = janus_buffer_const_data(input);
            size_t take = length;

            if ((uint64_t)take > remaining) {
                take = (size_t)remaining;
            }
            if (janus_http_response_write(response, data, take) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to write client response body");
                return -EIO;
            }
            if (janus_proxy_flush_client(client_io, output, error) != 0) {
                return -EIO;
            }
            janus_buffer_consume(input, take);
            remaining -= (uint64_t)take;
        }
    }
    return 0;
}

static int janus_proxy_stream_chunked(janus_io_t *upstream_io, janus_buffer_t *input,
                                      janus_http_response_t *response, janus_buffer_t *output,
                                      janus_io_t *client_io, janus_pool_t *pool,
                                      janus_error_t *error) {
    janus_http_limits_t limits;
    janus_http_body_decoder_t decoder;
    janus_proxy_sink_t sink;

    janus_http_limits_defaults(&limits);
    limits.max_body_bytes = JANUS_HTTP_LIMIT_UNLIMITED;

    if (janus_http_body_decoder_init(&decoder, JANUS_HTTP_BODY_CHUNKED, 0, &limits, pool) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to initialize upstream body decoder");
        return -ENOMEM;
    }

    sink.response = response;
    sink.output = output;
    sink.client_io = client_io;
    sink.error = error;

    for (;;) {
        size_t consumed = 0;
        size_t length = janus_buffer_length(input);
        int result;

        if (length == 0) {
            bool eof = false;
            int read_result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (read_result != 0) {
                janus_http_body_decoder_destroy(&decoder);
                return read_result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream closed mid-chunk");
                janus_http_body_decoder_destroy(&decoder);
                return -EIO;
            }
            continue;
        }

        result = janus_http_body_decode(&decoder, janus_buffer_const_data(input), length, &consumed,
                                        janus_proxy_stream_sink, &sink);
        janus_buffer_consume(input, consumed);

        if (result == JANUS_HTTP_BODY_DONE) {
            janus_http_body_decoder_destroy(&decoder);
            return 0;
        }
        if (result == JANUS_HTTP_BODY_ERROR) {
            JANUS_ERROR_SET(error, -EIO, "invalid upstream chunked body");
            janus_http_body_decoder_destroy(&decoder);
            return -EIO;
        }
        if (consumed == 0) {
            bool eof = false;
            int read_result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (read_result != 0) {
                janus_http_body_decoder_destroy(&decoder);
                return read_result;
            }
            if (eof) {
                JANUS_ERROR_SET(error, -EIO, "upstream closed mid-chunk");
                janus_http_body_decoder_destroy(&decoder);
                return -EIO;
            }
        }
    }
}

static int janus_proxy_stream_close(janus_io_t *upstream_io, janus_buffer_t *input,
                                    janus_http_response_t *response, janus_buffer_t *output,
                                    janus_io_t *client_io, janus_error_t *error) {
    for (;;) {
        size_t length = janus_buffer_length(input);

        if (length > 0) {
            if (janus_http_response_write(response, janus_buffer_const_data(input), length) != 0) {
                JANUS_ERROR_SET(error, -EIO, "failed to write client response body");
                return -EIO;
            }
            if (janus_proxy_flush_client(client_io, output, error) != 0) {
                return -EIO;
            }
            janus_buffer_consume(input, length);
            continue;
        }

        {
            bool eof = false;
            int result = janus_proxy_read_more(upstream_io, input, &eof, error);

            if (result != 0) {
                return result;
            }
            if (eof) {
                return 0;
            }
        }
    }
}

static size_t janus_proxy_select_start(const janus_reverse_proxy_config_t *config,
                                       const char *peer) {
    size_t count = config->upstream_count;

    if (config->lb_policy == JANUS_LB_IP_HASH) {
        uint64_t hash = 1469598103934665603ULL;
        const char *text = peer != NULL ? peer : "";

        while (*text != '\0') {
            hash ^= (uint64_t)(unsigned char)*text++;
            hash *= 1099511628211ULL;
        }
        return (size_t)(hash % (uint64_t)count);
    }

    if (config->lb_policy == JANUS_LB_WEIGHTED_ROUND_ROBIN) {
        uint64_t total_weight = 0;
        size_t index;
        unsigned int slot;

        for (index = 0; index < count; index++) {
            total_weight += config->upstreams[index].weight;
        }
        if (total_weight == 0) {
            total_weight = (uint64_t)count;
        }
        slot = atomic_fetch_add_explicit(&janus_proxy_round_robin, 1u, memory_order_relaxed);
        {
            uint64_t position = (uint64_t)slot % total_weight;

            for (index = 0; index < count; index++) {
                uint64_t weight = config->upstreams[index].weight;

                if (weight == 0) {
                    weight = 1;
                }
                if (position < weight) {
                    return index;
                }
                position -= weight;
            }
        }
        return 0;
    }

    {
        unsigned int slot =
            atomic_fetch_add_explicit(&janus_proxy_round_robin, 1u, memory_order_relaxed);

        if (config->lb_policy == JANUS_LB_RANDOM) {
            slot ^= slot << 13;
            slot ^= slot >> 17;
            slot ^= slot << 5;
        }
        return (size_t)(slot % (unsigned int)count);
    }
}

static int janus_proxy_connect_upstreams(const janus_reverse_proxy_config_t *config,
                                         size_t start_index,
                                         const janus_upstream_config_t **upstream_out,
                                         janus_socket_t *fd_out, janus_error_t *error) {
    size_t count = config->upstream_count;
    size_t attempt;
    int last_error = -EIO;

    for (attempt = 0; attempt < count; attempt++) {
        size_t index = (start_index + attempt) % count;
        const janus_upstream_config_t *upstream = &config->upstreams[index];
        char connect_host[256];
        const char *host = upstream->host;
        janus_socket_t fd = JANUS_INVALID_SOCKET;
        janus_error_t local_error;
        int result;

        if (upstream->host_len >= 2u && upstream->host[0] == '[' &&
            upstream->host[upstream->host_len - 1u] == ']') {
            if (upstream->host_len - 1u > sizeof(connect_host)) {
                continue;
            }
            memcpy(connect_host, upstream->host + 1, upstream->host_len - 2u);
            connect_host[upstream->host_len - 2u] = '\0';
            host = connect_host;
        }

        janus_error_clear(&local_error);
        result = janus_net_connect(host, upstream->port, false, &fd, &local_error);
        if (result != 0) {
            last_error = result;
            continue;
        }

        (void)janus_net_set_nodelay(fd, true);
        (void)janus_net_set_recv_timeout(fd, JANUS_PROXY_IO_TIMEOUT_MS);
        (void)janus_net_set_send_timeout(fd, JANUS_PROXY_IO_TIMEOUT_MS);
        *upstream_out = upstream;
        *fd_out = fd;
        return 0;
    }

    JANUS_ERROR_SET(error, last_error, "all upstreams failed");
    return last_error;
}

static int janus_proxy_build_request(const janus_http_request_t *request,
                                     const janus_upstream_config_t *upstream,
                                     const unsigned char *body, size_t body_length,
                                     const char *peer, janus_buffer_t *output,
                                     janus_error_t *error) {
    const janus_http_header_t *header;
    const char *method = request->method_name;
    size_t method_len = request->method_len;

    if (method == NULL) {
        method = janus_http_method_name(request->method);
        method_len = method != NULL ? strlen(method) : 0;
    }
    if (method == NULL || method_len == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "request has no method");
        return -EINVAL;
    }

    if (janus_buffer_append(output, method, method_len) != 0 ||
        janus_buffer_append(output, " ", 1) != 0) {
        goto overflow;
    }

    if (request->path != NULL && request->path_len > 0) {
        if (janus_buffer_append(output, request->path, request->path_len) != 0) {
            goto overflow;
        }
    } else if (janus_buffer_append(output, "/", 1) != 0) {
        goto overflow;
    }

    if (request->query != NULL && request->query_len > 0) {
        if (janus_buffer_append(output, "?", 1) != 0 ||
            janus_buffer_append(output, request->query, request->query_len) != 0) {
            goto overflow;
        }
    }

    if (janus_buffer_append(output, " HTTP/1.1\r\n", sizeof(" HTTP/1.1\r\n") - 1u) != 0) {
        goto overflow;
    }

    for (header = request->headers.head; header != NULL; header = header->next) {
        if (janus_proxy_header_skip(header->name, header->name_len) ||
            janus_proxy_nominated(&request->headers, header->name, header->name_len)) {
            continue;
        }
        if (janus_buffer_append(output, header->name, header->name_len) != 0 ||
            janus_buffer_append(output, ": ", sizeof(": ") - 1u) != 0 ||
            janus_buffer_append(output, header->value, header->value_len) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }

    if (janus_buffer_append(output, "Host: ", sizeof("Host: ") - 1u) != 0) {
        goto overflow;
    }
    if (request->host != NULL && request->host_len > 0) {
        if (janus_buffer_append(output, request->host, request->host_len) != 0) {
            goto overflow;
        }
    } else if (janus_buffer_append(output, upstream->host, upstream->host_len) != 0) {
        goto overflow;
    }
    if (janus_buffer_append(output, "\r\nConnection: close\r\n",
                            sizeof("\r\nConnection: close\r\n") - 1u) != 0) {
        goto overflow;
    }

    if (request->body_mode != JANUS_HTTP_BODY_NONE) {
        char content_length[32];
        int written = snprintf(content_length, sizeof(content_length), "Content-Length: %llu\r\n",
                               (unsigned long long)body_length);

        if (written < 0 || (size_t)written >= sizeof(content_length) ||
            janus_buffer_append(output, content_length, (size_t)written) != 0) {
            goto overflow;
        }
    }

    if (peer != NULL && peer[0] != '\0') {
        if (janus_buffer_append(output, "X-Forwarded-For: ", sizeof("X-Forwarded-For: ") - 1u) !=
                0 ||
            janus_buffer_append(output, peer, strlen(peer)) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }
    if (janus_buffer_append(output, "X-Forwarded-Proto: http\r\n",
                            sizeof("X-Forwarded-Proto: http\r\n") - 1u) != 0) {
        goto overflow;
    }
    if (request->host != NULL && request->host_len > 0) {
        if (janus_buffer_append(output, "X-Forwarded-Host: ", sizeof("X-Forwarded-Host: ") - 1u) !=
                0 ||
            janus_buffer_append(output, request->host, request->host_len) != 0 ||
            janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
            goto overflow;
        }
    }
    if (janus_buffer_append(output, "\r\n", sizeof("\r\n") - 1u) != 0) {
        goto overflow;
    }
    if (body_length > 0 && janus_buffer_append(output, body, body_length) != 0) {
        goto overflow;
    }

    return 0;

overflow:
    JANUS_ERROR_SET(error, -EOVERFLOW, "out of memory building upstream request");
    return -EOVERFLOW;
}

static int janus_proxy_write_all(janus_io_t *io, const unsigned char *data, size_t length,
                                 janus_error_t *error) {
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(io, data + offset, length - offset, &written);

        if (result == 0 && written > 0) {
            offset += written;
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            JANUS_ERROR_SET(error, -ETIMEDOUT, "upstream write timed out");
            return -ETIMEDOUT;
        }
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "upstream write failed");
            return result;
        }
        JANUS_ERROR_SET(error, -EIO, "upstream write made no progress");
        return -EIO;
    }
    return 0;
}

int janus_http_proxy_request(const janus_reverse_proxy_config_t *config,
                             const janus_http_request_t *request, const unsigned char *body,
                             size_t body_length, const char *peer, janus_io_t *client_io,
                             janus_pool_t *client_pool, janus_buffer_t *client_output,
                             janus_logger_t *logger, int *status_out, bool *keep_alive_out,
                             bool *started_out, janus_error_t *error) {
    const janus_upstream_config_t *upstream = NULL;
    janus_socket_t upstream_fd = JANUS_INVALID_SOCKET;
    janus_io_t upstream_io;
    janus_buffer_t outgoing;
    janus_buffer_t input;
    janus_proxy_response_meta_t meta;
    janus_http_response_t response;
    bool outgoing_initialized = false;
    bool input_initialized = false;
    bool no_body;
    int result = 0;

    (void)logger;

    if (config == NULL || request == NULL || client_io == NULL || client_pool == NULL ||
        client_output == NULL || status_out == NULL || keep_alive_out == NULL ||
        started_out == NULL || config->upstream_count == 0 || config->upstreams == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid proxy arguments");
        return -EINVAL;
    }

    *started_out = false;
    *keep_alive_out = false;

    if (request->target_form == JANUS_HTTP_TARGET_FORM_AUTHORITY) {
        JANUS_ERROR_SET(error, -ENOTSUP, "CONNECT tunnelling is not implemented");
        return -ENOTSUP;
    }

    {
        size_t start_index = janus_proxy_select_start(config, peer);

        result = janus_proxy_connect_upstreams(config, start_index, &upstream, &upstream_fd, error);
        if (result != 0) {
            return result;
        }
    }

    if (janus_buffer_init(&outgoing, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory building upstream request");
        result = -ENOMEM;
        goto out;
    }
    outgoing_initialized = true;
    if (janus_buffer_init(&input, JANUS_PROXY_READ_CHUNK) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory reading upstream response");
        result = -ENOMEM;
        goto out;
    }
    input_initialized = true;

    result =
        janus_proxy_build_request(request, upstream, body, body_length, peer, &outgoing, error);
    if (result != 0) {
        goto out;
    }

    janus_io_init(&upstream_io, upstream_fd);
    result = janus_proxy_write_all(&upstream_io, janus_buffer_const_data(&outgoing),
                                   janus_buffer_length(&outgoing), error);
    if (result != 0) {
        goto out;
    }

    result = janus_proxy_read_headers(&upstream_io, &input, client_pool, &meta, error);
    if (result != 0) {
        goto out;
    }

    result = janus_proxy_begin_client_response(request, &meta, client_io, client_pool,
                                               client_output, &response, started_out, error);
    if (result != 0) {
        goto out;
    }

    no_body = request->method == JANUS_HTTP_METHOD_HEAD || meta.status == 204 || meta.status == 304;
    if (!no_body) {
        if (meta.has_content_length) {
            result = janus_proxy_stream_fixed(&upstream_io, &input, meta.content_length, &response,
                                              client_output, client_io, error);
        } else if (meta.chunked) {
            result = janus_proxy_stream_chunked(&upstream_io, &input, &response, client_output,
                                                client_io, client_pool, error);
        } else {
            result = janus_proxy_stream_close(&upstream_io, &input, &response, client_output,
                                              client_io, error);
        }
        if (result != 0) {
            goto out;
        }
    }

    if (janus_http_response_end(&response) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to finish client response");
        result = -EIO;
        goto out;
    }
    if (janus_proxy_flush_client(client_io, client_output, error) != 0) {
        result = -EIO;
        goto out;
    }

    *status_out = meta.status;
    *keep_alive_out = response.keep_alive;

out:
    if (janus_net_is_valid(upstream_fd)) {
        janus_net_close(upstream_fd);
    }
    if (input_initialized) {
        janus_buffer_free(&input);
    }
    if (outgoing_initialized) {
        janus_buffer_free(&outgoing);
    }
    return result;
}
