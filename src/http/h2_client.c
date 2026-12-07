#include "janus/http/h2_client.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "janus/http/h2.h"
#include "janus/http/h2_response.h"
#include "janus/http/method.h"
#include "janus/server/metrics.h"

#define JANUS_H2_CLIENT_MAX_WINDOW 0x7fffffffu

#define JANUS_H2_CLIENT_MAX_FRAME 16384u
#define JANUS_H2_CLIENT_WINDOW 65535u
#define JANUS_H2_CLIENT_MAX_BODY (16u * 1024u * 1024u)

static int janus_h2_client_append_frame(janus_buffer_t *output, uint8_t type, uint8_t flags,
                                        uint32_t stream_id, const unsigned char *payload,
                                        size_t length) {
    janus_h2_frame_header_t header;
    unsigned char encoded[9];
    int result;

    if (length > 0xffffffu) {
        return -E2BIG;
    }
    header.length = (uint32_t)length;
    header.type = type;
    header.flags = flags;
    header.stream_id = stream_id;
    result = janus_h2_frame_header_encode(&header, encoded);
    if (result != 0) {
        return result;
    }
    result = janus_buffer_append(output, encoded, sizeof(encoded));
    if (result == 0 && length != 0) {
        result = janus_buffer_append(output, payload, length);
    }
    return result;
}

static int janus_h2_client_write_all(janus_io_t *io, janus_buffer_t *output, janus_error_t *error) {
    size_t offset = 0;
    size_t length = janus_buffer_length(output);
    const unsigned char *data = janus_buffer_const_data(output);

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(io, data + offset, length - offset, &written);

        if (result == 0 && written != 0) {
            offset += written;
            continue;
        }
        JANUS_ERROR_SET(error, result != 0 ? result : -EIO, "HTTP/2 upstream write failed");
        return result != 0 ? result : -EIO;
    }
    janus_buffer_clear(output);
    return 0;
}

static int janus_h2_client_read_more(janus_io_t *io, janus_buffer_t *input, bool *eof,
                                     janus_error_t *error) {
    unsigned char scratch[4096];
    size_t bytes_read = 0;
    int result = janus_io_read(io, scratch, sizeof(scratch), &bytes_read);

    *eof = false;
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "HTTP/2 upstream read failed");
        return result;
    }
    if (bytes_read == 0) {
        *eof = true;
        return 0;
    }
    if (janus_buffer_append(input, scratch, bytes_read) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering HTTP/2 response");
        return -ENOMEM;
    }
    return 0;
}

static int janus_h2_client_send_header_block(janus_buffer_t *outgoing, const unsigned char *block,
                                             size_t length, uint32_t stream_id, bool end_stream,
                                             janus_error_t *error) {
    size_t offset = 0;
    int result;

    if (length == 0) {
        return janus_h2_client_append_frame(
            outgoing, JANUS_H2_FRAME_HEADERS,
            (uint8_t)(JANUS_H2_FLAG_END_HEADERS | (end_stream ? JANUS_H2_FLAG_END_STREAM : 0)),
            stream_id, NULL, 0);
    }
    while (offset < length) {
        size_t chunk = length - offset;
        bool first = offset == 0;
        uint8_t flags = 0;

        if (chunk > JANUS_H2_CLIENT_MAX_FRAME) {
            chunk = JANUS_H2_CLIENT_MAX_FRAME;
        }
        if (first && end_stream) {
            flags |= JANUS_H2_FLAG_END_STREAM;
        }
        if (offset + chunk == length) {
            flags |= JANUS_H2_FLAG_END_HEADERS;
        }
        result = janus_h2_client_append_frame(
            outgoing, first ? JANUS_H2_FRAME_HEADERS : JANUS_H2_FRAME_CONTINUATION, flags,
            stream_id, block + offset, chunk);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to encode HTTP/2 request headers");
            return result;
        }
        offset += chunk;
    }
    return 0;
}

static char *janus_h2_client_copy_lower(janus_pool_t *pool, const char *data, size_t length) {
    char *copy = (char *)janus_pool_alloc(pool, length + 1u);
    size_t index;

    if (copy == NULL) {
        return NULL;
    }
    for (index = 0; index < length; index++) {
        unsigned char ch = (unsigned char)data[index];

        copy[index] = (char)(ch >= 'A' && ch <= 'Z' ? ch + ('a' - 'A') : ch);
    }
    copy[length] = '\0';
    return copy;
}

static bool janus_h2_client_build_path(const janus_http_request_t *request, janus_pool_t *pool,
                                       char **path_out, size_t *path_len_out) {
    size_t path_len = request->path_len != 0 ? request->path_len : 1u;
    size_t total = path_len + (request->query_len != 0 ? request->query_len + 1u : 0u);
    char *path = (char *)janus_pool_alloc(pool, total);

    if (path == NULL) {
        return false;
    }
    if (request->path_len != 0) {
        memcpy(path, request->path, request->path_len);
    } else {
        path[0] = '/';
    }
    if (request->query_len != 0) {
        path[path_len] = '?';
        memcpy(path + path_len + 1u, request->query, request->query_len);
    }
    *path_out = path;
    *path_len_out = total;
    return true;
}

static bool janus_h2_client_skip_header(const char *name, size_t length) {
    static const char *const skipped[] = {
        "connection", "keep-alive", "proxy-connection", "transfer-encoding", "upgrade",
        "host",       "te",         "trailer",          "content-length",
    };
    size_t index;

    for (index = 0; index < sizeof(skipped) / sizeof(skipped[0]); index++) {
        if (length == strlen(skipped[index]) && memcmp(name, skipped[index], length) == 0) {
            return true;
        }
    }
    return false;
}

static int janus_h2_client_apply_headers(const janus_h2_header_field_t *decoded, size_t count,
                                         janus_h2_client_response_t *response, bool *headers_done,
                                         unsigned int *interim_responses, bool end_stream,
                                         bool *done) {
    bool status_seen = false;
    bool seen_regular = false;
    int status = 0;
    size_t index;

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &decoded[index];

        if (field->name_len == 0) {
            return -EINVAL;
        }
        if (field->name[0] == ':') {
            if (*headers_done || status_seen || seen_regular ||
                janus_h2_response_status_parse(field, &status) != 0) {
                return -EINVAL;
            }
            status_seen = true;
            continue;
        }
        seen_regular = true;
        if (!janus_h2_header_fields_valid(field, 1)) {
            return -EINVAL;
        }
    }
    if (status_seen && *headers_done) {
        return -EINVAL;
    }
    if (status_seen && status < 200) {
        if (*interim_responses >= 8u) {
            return -E2BIG;
        }
        (*interim_responses)++;
        return end_stream ? -EINVAL : 0;
    }
    if (!*headers_done && !status_seen) {
        return -EINVAL;
    }
    if (*headers_done && !end_stream) {
        return -EINVAL;
    }
    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &decoded[index];
        janus_http_headers_t *target;
        int result;

        if (field->name[0] == ':') {
            continue;
        }
        target = *headers_done ? &response->trailers : &response->headers;
        result = janus_http_headers_add(target, field->name, field->name_len, field->value,
                                        field->value_len);
        if (result != 0) {
            return result;
        }
    }
    if (status_seen) {
        response->status = status;
    }
    *headers_done = true;
    if (end_stream) {
        *done = true;
    }
    return 0;
}

static int janus_h2_client_send_body(janus_io_t *io, janus_buffer_t *outgoing,
                                     const unsigned char *body, size_t body_length,
                                     size_t *body_offset, const janus_http_headers_t *trailers,
                                     bool *request_done, int64_t *connection_window,
                                     int64_t *stream_window, janus_h2_hpack_context_t *encoder,
                                     janus_buffer_t *block, janus_pool_t *pool,
                                     janus_error_t *error) {
    size_t offset = *body_offset;

    while (offset < body_length) {
        size_t chunk = body_length - offset;
        int64_t available =
            *connection_window < *stream_window ? *connection_window : *stream_window;
        bool end_stream;
        uint8_t flags;
        int result;

        if (available <= 0) {
            break;
        }
        if ((int64_t)chunk > available) {
            chunk = (size_t)available;
        }
        if (chunk > JANUS_H2_CLIENT_MAX_FRAME) {
            chunk = JANUS_H2_CLIENT_MAX_FRAME;
        }
        end_stream = offset + chunk == body_length && (trailers == NULL || trailers->count == 0);
        flags = end_stream ? JANUS_H2_FLAG_END_STREAM : 0;
        result = janus_h2_client_append_frame(outgoing, JANUS_H2_FRAME_DATA, flags, 1,
                                              body + offset, chunk);
        if (result != 0) {
            return result;
        }
        offset += chunk;
        *connection_window -= (int64_t)chunk;
        *stream_window -= (int64_t)chunk;
        if (end_stream) {
            *request_done = true;
        }
    }
    if (offset == body_length && !*request_done && trailers != NULL) {
        janus_h2_header_field_t *fields;
        size_t count = 0;
        size_t index = 0;
        const janus_http_header_t *header;
        int result = 0;

        for (header = trailers->head; header != NULL; header = header->next) {
            if (!janus_h2_client_skip_header(header->name, header->name_len) &&
                header->name[0] != ':') {
                count++;
            }
        }
        fields = (janus_h2_header_field_t *)calloc(count != 0 ? count : 1u, sizeof(*fields));
        if (fields == NULL) {
            return -ENOMEM;
        }
        for (header = trailers->head; header != NULL && result == 0; header = header->next) {
            if (janus_h2_client_skip_header(header->name, header->name_len) ||
                header->name[0] == ':') {
                continue;
            }
            fields[index].name = janus_h2_client_copy_lower(pool, header->name, header->name_len);
            if (fields[index].name == NULL) {
                result = -ENOMEM;
                break;
            }
            fields[index].name_len = header->name_len;
            fields[index].value = header->value;
            fields[index].value_len = header->value_len;
            index++;
        }
        if (result == 0) {
            result = janus_h2_hpack_encode_context(encoder, fields, index, block);
        }
        if (result == 0) {
            result = janus_h2_client_send_header_block(outgoing, janus_buffer_const_data(block),
                                                       janus_buffer_length(block), 1, true, error);
        }
        free(fields);
        janus_buffer_clear(block);
        if (result != 0) {
            return result;
        }
        *request_done = true;
    }
    *body_offset = offset;
    return janus_h2_client_write_all(io, outgoing, error);
}

int janus_h2_client_request(janus_io_t *io, const janus_http_request_t *request, const char *scheme,
                            const unsigned char *body, size_t body_length,
                            const janus_http_headers_t *trailers, janus_pool_t *pool,
                            janus_h2_client_response_t *response, janus_error_t *error) {
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_h2_header_field_t *fields = NULL;
    janus_buffer_t block;
    janus_buffer_t outgoing;
    janus_buffer_t input;
    janus_buffer_t header_block;
    size_t field_count = 0;
    size_t index;
    const janus_http_header_t *header;
    char *path = NULL;
    size_t path_len = 0;
    char *method;
    size_t method_len;
    char *authority;
    size_t authority_len;
    bool done = false;
    bool headers_done = false;
    bool bodyless = false;
    unsigned int interim_responses = 0;
    bool pending_end_stream = false;
    size_t body_offset = 0;
    bool request_done;
    int64_t connection_send_window = JANUS_H2_CLIENT_WINDOW;
    int64_t stream_send_window = JANUS_H2_CLIENT_WINDOW;
    int64_t connection_recv_window = (int64_t)JANUS_H2_CLIENT_MAX_WINDOW;
    int64_t stream_recv_window = (int64_t)JANUS_H2_CLIENT_MAX_WINDOW;
    uint32_t peer_initial_window = JANUS_H2_CLIENT_WINDOW;
    bool block_initialized = false;
    bool outgoing_initialized = false;
    bool input_initialized = false;
    bool response_block_initialized = false;
    int result = -EIO;

    if (io == NULL || request == NULL || pool == NULL || response == NULL || scheme == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 client request arguments");
        return -EINVAL;
    }
    if (!janus_h2_client_build_path(request, pool, &path, &path_len)) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory building HTTP/2 path");
        return -ENOMEM;
    }
    if (request->method_name != NULL) {
        method = janus_h2_client_copy_lower(pool, request->method_name, request->method_len);
        method_len = request->method_len;
    } else {
        const char *method_name = janus_http_method_name(request->method);

        if (method_name == NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 upstream request has no method");
            return -EINVAL;
        }
        method = janus_h2_client_copy_lower(pool, method_name, strlen(method_name));
        method_len = strlen(method_name);
    }
    authority = janus_h2_client_copy_lower(pool, request->host, request->host_len);
    if (method == NULL || authority == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 request fields");
        return -ENOMEM;
    }
    authority_len = request->host_len;
    for (header = request->headers.head; header != NULL; header = header->next) {
        if (!janus_h2_client_skip_header(header->name, header->name_len) &&
            !(request->request_id != NULL &&
              janus_http_header_name_equals(header->name, header->name_len, "x-request-id"))) {
            field_count++;
        }
    }
    fields = (janus_h2_header_field_t *)calloc(field_count + 5u, sizeof(*fields));
    if (fields == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 request headers");
        return -ENOMEM;
    }
    fields[0] = (janus_h2_header_field_t){":method", 7, method, method_len};
    fields[1] = (janus_h2_header_field_t){":scheme", 7, scheme, strlen(scheme)};
    fields[2] = (janus_h2_header_field_t){":authority", 10, authority, authority_len};
    fields[3] = (janus_h2_header_field_t){":path", 5, path, path_len};
    index = 4;
    for (header = request->headers.head; header != NULL; header = header->next) {
        char *name;

        if (janus_h2_client_skip_header(header->name, header->name_len) ||
            (request->request_id != NULL &&
             janus_http_header_name_equals(header->name, header->name_len, "x-request-id"))) {
            continue;
        }
        name = janus_h2_client_copy_lower(pool, header->name, header->name_len);
        if (name == NULL) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying HTTP/2 header name");
            goto cleanup;
        }
        fields[index].name = name;
        fields[index].name_len = header->name_len;
        fields[index].value = header->value;
        fields[index].value_len = header->value_len;
        index++;
    }
    if (request->request_id != NULL) {
        fields[index].name = "x-request-id";
        fields[index].name_len = 12;
        fields[index].value = request->request_id;
        fields[index].value_len = request->request_id_len;
        index++;
    }

    if (janus_h2_hpack_context_init(&encoder, 4096) != 0 ||
        janus_h2_hpack_context_init(&decoder, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to initialize HTTP/2 client HPACK");
        goto cleanup;
    }
    if (janus_buffer_init(&block, 256) != 0 || janus_buffer_init(&outgoing, 256) != 0 ||
        janus_buffer_init(&input, 4096) != 0 || janus_buffer_init(&header_block, 1024) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "failed to allocate HTTP/2 client buffers");
        goto cleanup;
    }
    block_initialized = true;
    outgoing_initialized = true;
    input_initialized = true;
    response_block_initialized = true;

    static const unsigned char settings_payload[] = {
        0x00, 0x01, 0x00, 0x00, 0x00, 0x00, /* HEADER_TABLE_SIZE = 0 */
        0x00, 0x02, 0x00, 0x00, 0x00, 0x00, /* ENABLE_PUSH = 0 */
        0x00, 0x04, 0x7f, 0xff, 0xff, 0xff, /* INITIAL_WINDOW_SIZE = max */
    };

    result = janus_buffer_append(&outgoing, JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN);
    if (result == 0) {
        result = janus_h2_client_append_frame(&outgoing, JANUS_H2_FRAME_SETTINGS, 0, 0,
                                              settings_payload, sizeof(settings_payload));
    }
    if (result == 0) {
        result = janus_h2_window_update_encode(&outgoing, 0,
                                               JANUS_H2_CLIENT_MAX_WINDOW - JANUS_H2_CLIENT_WINDOW);
    }
    if (result == 0) {
        result = janus_h2_hpack_encode_context(encoder, fields, index, &block);
    }
    request_done = body_length == 0 && (trailers == NULL || trailers->count == 0);
    if (result == 0) {
        result =
            janus_h2_client_send_header_block(&outgoing, janus_buffer_const_data(&block),
                                              janus_buffer_length(&block), 1, request_done, error);
    }
    janus_buffer_clear(&block);
    if (result == 0) {
        result = janus_h2_client_write_all(io, &outgoing, error);
    }
    if (result != 0) {
        goto cleanup;
    }

    while (!done) {
        if (!request_done) {
            result = janus_h2_client_send_body(io, &outgoing, body, body_length, &body_offset,
                                               trailers, &request_done, &connection_send_window,
                                               &stream_send_window, encoder, &block, pool, error);
            if (result != 0) {
                break;
            }
        }
        janus_h2_frame_header_t frame;
        size_t available;
        const unsigned char *data;
        const unsigned char *payload;

        available = janus_buffer_length(&input);
        data = janus_buffer_const_data(&input);
        if (available < 9u) {
            bool eof = false;

            result = janus_h2_client_read_more(io, &input, &eof, error);
            if (result != 0 || eof) {
                if (eof && result == 0) {
                    JANUS_ERROR_SET(error, -ECONNRESET, "HTTP/2 upstream closed early");
                    result = -ECONNRESET;
                }
                break;
            }
            continue;
        }
        result = janus_h2_frame_header_parse(data, available, 0xffffffu, &frame);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "invalid HTTP/2 upstream frame");
            break;
        }
        if (available < (size_t)frame.length + 9u) {
            bool eof = false;

            result = janus_h2_client_read_more(io, &input, &eof, error);
            if (result != 0 || eof) {
                if (eof && result == 0) {
                    JANUS_ERROR_SET(error, -ECONNRESET, "HTTP/2 upstream closed mid-frame");
                    result = -ECONNRESET;
                }
                break;
            }
            continue;
        }
        payload = data + 9;
        result = janus_h2_frame_validate(&frame, payload, frame.length);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "invalid HTTP/2 upstream frame payload");
            break;
        }
        if (frame.type == JANUS_H2_FRAME_SETTINGS) {
            if ((frame.flags & JANUS_H2_FLAG_ACK) == 0) {
                janus_h2_settings_t settings;

                result = janus_h2_settings_parse(payload, frame.length, &settings);
                if (result == 0 && settings.has_initial_window_size) {
                    int64_t delta = (int64_t)settings.initial_window_size - peer_initial_window;

                    if (stream_send_window + delta > (int64_t)JANUS_H2_CLIENT_MAX_WINDOW ||
                        stream_send_window + delta < 0) {
                        result = -EINVAL;
                    } else {
                        stream_send_window += delta;
                        peer_initial_window = settings.initial_window_size;
                    }
                }
                if (result == 0) {
                    result = janus_h2_client_append_frame(&outgoing, JANUS_H2_FRAME_SETTINGS,
                                                          JANUS_H2_FLAG_ACK, 0, NULL, 0);
                }
                if (result == 0) {
                    result = janus_h2_client_write_all(io, &outgoing, error);
                }
            }
        } else if (frame.type == JANUS_H2_FRAME_WINDOW_UPDATE) {
            uint32_t increment = (((uint32_t)payload[0] & 0x7fu) << 24) |
                                 ((uint32_t)payload[1] << 16) | ((uint32_t)payload[2] << 8) |
                                 (uint32_t)payload[3];

            if (frame.stream_id == 0) {
                if (connection_send_window + increment > (int64_t)JANUS_H2_CLIENT_MAX_WINDOW) {
                    result = -EINVAL;
                } else {
                    connection_send_window += increment;
                }
            } else if (frame.stream_id == 1) {
                if (stream_send_window + increment > (int64_t)JANUS_H2_CLIENT_MAX_WINDOW) {
                    result = -EINVAL;
                } else {
                    stream_send_window += increment;
                }
            }
        } else if (frame.type == JANUS_H2_FRAME_PING) {
            if ((frame.flags & JANUS_H2_FLAG_ACK) == 0) {
                result = janus_h2_client_append_frame(&outgoing, JANUS_H2_FRAME_PING,
                                                      JANUS_H2_FLAG_ACK, 0, payload, 8);
                if (result == 0) {
                    result = janus_h2_client_write_all(io, &outgoing, error);
                }
            }
        } else if (frame.type == JANUS_H2_FRAME_HEADERS) {
            size_t offset = 0;
            size_t padding = 0;
            size_t fragment_len;

            if ((frame.flags & JANUS_H2_FLAG_PADDED) != 0) {
                padding = payload[0];
                offset = 1;
            }
            if ((frame.flags & JANUS_H2_FLAG_PRIORITY) != 0) {
                offset += 5;
            }
            fragment_len = frame.length - offset - padding;
            pending_end_stream = (frame.flags & JANUS_H2_FLAG_END_STREAM) != 0;
            if (janus_buffer_append(&header_block, payload + offset, fragment_len) != 0) {
                result = -ENOMEM;
                break;
            }
            if ((frame.flags & JANUS_H2_FLAG_END_HEADERS) != 0) {
                janus_h2_header_field_t decoded[128];
                size_t count = 0;
                size_t consumed = 0;

                {
                    size_t block_length = janus_buffer_length(&header_block);

                    result = janus_h2_hpack_decode_context(
                        decoder, janus_buffer_const_data(&header_block), block_length, decoded, 128,
                        &count, &consumed, 65536);
                    janus_buffer_clear(&header_block);
                    if (result != 0) {
                        JANUS_ERROR_SET(error, result, "invalid HTTP/2 upstream headers");
                        break;
                    }
                    if (consumed != block_length) {
                        JANUS_ERROR_SET(error, -EINVAL,
                                        "trailing data in HTTP/2 upstream header block");
                        result = -EINVAL;
                        break;
                    }
                }
                result =
                    janus_h2_client_apply_headers(decoded, count, response, &headers_done,
                                                  &interim_responses, pending_end_stream, &done);
                if (result != 0) {
                    janus_metrics_record_upstream_protocol_error();
                    JANUS_ERROR_SET(error, result, "invalid HTTP/2 upstream headers");
                    break;
                }
                if (headers_done) {
                    bodyless = request->method == JANUS_HTTP_METHOD_HEAD ||
                               response->status == 204 || response->status == 304;
                }
            }
        } else if (frame.type == JANUS_H2_FRAME_CONTINUATION) {
            if (janus_buffer_append(&header_block, payload, frame.length) != 0) {
                result = -ENOMEM;
                break;
            }
            if ((frame.flags & JANUS_H2_FLAG_END_HEADERS) != 0) {
                janus_h2_header_field_t decoded[128];
                size_t count = 0;
                size_t consumed = 0;

                {
                    size_t block_length = janus_buffer_length(&header_block);

                    result = janus_h2_hpack_decode_context(
                        decoder, janus_buffer_const_data(&header_block), block_length, decoded, 128,
                        &count, &consumed, 65536);
                    janus_buffer_clear(&header_block);
                    if (result != 0) {
                        JANUS_ERROR_SET(error, result, "invalid HTTP/2 upstream headers");
                        break;
                    }
                    if (consumed != block_length) {
                        JANUS_ERROR_SET(error, -EINVAL,
                                        "trailing data in HTTP/2 upstream header block");
                        result = -EINVAL;
                        break;
                    }
                }
                result =
                    janus_h2_client_apply_headers(decoded, count, response, &headers_done,
                                                  &interim_responses, pending_end_stream, &done);
                if (result != 0) {
                    janus_metrics_record_upstream_protocol_error();
                    JANUS_ERROR_SET(error, result, "invalid HTTP/2 upstream headers");
                    break;
                }
                if (headers_done) {
                    bodyless = request->method == JANUS_HTTP_METHOD_HEAD ||
                               response->status == 204 || response->status == 304;
                }
            }
        } else if (frame.type == JANUS_H2_FRAME_DATA) {
            size_t offset = 0;
            size_t padding = 0;
            size_t data_len;

            if ((frame.flags & JANUS_H2_FLAG_PADDED) != 0) {
                padding = payload[0];
                offset = 1;
            }
            data_len = frame.length - offset - padding;
            if (bodyless && data_len != 0) {
                JANUS_ERROR_SET(error, -EINVAL,
                                "HTTP/2 upstream sent data for a bodyless response");
                result = -EINVAL;
                break;
            }
            if (data_len > JANUS_H2_CLIENT_MAX_BODY ||
                janus_buffer_length(&response->body) > JANUS_H2_CLIENT_MAX_BODY - data_len) {
                result = -E2BIG;
                break;
            }
            if (janus_buffer_append(&response->body, payload + offset, data_len) != 0) {
                result = -ENOMEM;
                break;
            }
            if ((int64_t)frame.length > stream_recv_window ||
                (int64_t)frame.length > connection_recv_window) {
                result = -EINVAL;
                break;
            }
            stream_recv_window -= (int64_t)frame.length;
            connection_recv_window -= (int64_t)frame.length;
            if (connection_recv_window < (int64_t)JANUS_H2_CLIENT_MAX_WINDOW / 4) {
                uint32_t increment = JANUS_H2_CLIENT_MAX_WINDOW - (uint32_t)connection_recv_window;

                result = janus_h2_window_update_encode(&outgoing, 0, increment);
                if (result == 0) {
                    connection_recv_window = (int64_t)JANUS_H2_CLIENT_MAX_WINDOW;
                }
            }
            if (result == 0 && stream_recv_window < (int64_t)JANUS_H2_CLIENT_MAX_WINDOW / 4) {
                uint32_t increment = JANUS_H2_CLIENT_MAX_WINDOW - (uint32_t)stream_recv_window;

                result = janus_h2_window_update_encode(&outgoing, 1, increment);
                if (result == 0) {
                    stream_recv_window = (int64_t)JANUS_H2_CLIENT_MAX_WINDOW;
                }
            }
            if (result == 0 && janus_buffer_length(&outgoing) != 0) {
                result = janus_h2_client_write_all(io, &outgoing, error);
            }
            if ((frame.flags & JANUS_H2_FLAG_END_STREAM) != 0) {
                done = true;
            }
        } else if (frame.type == JANUS_H2_FRAME_RST_STREAM || frame.type == JANUS_H2_FRAME_GOAWAY) {
            JANUS_ERROR_SET(error, -ECONNRESET, "HTTP/2 upstream reset the stream");
            result = -ECONNRESET;
            break;
        }
        if (result != 0) {
            break;
        }
        janus_buffer_consume(&input, (size_t)frame.length + 9u);
    }

    if (result == 0 && response->status == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "HTTP/2 upstream response missing :status");
        result = -EINVAL;
    }
cleanup:
    if (response_block_initialized) {
        janus_buffer_free(&header_block);
    }
    if (input_initialized) {
        janus_buffer_free(&input);
    }
    if (outgoing_initialized) {
        janus_buffer_free(&outgoing);
    }
    if (block_initialized) {
        janus_buffer_free(&block);
    }
    free(fields);
    janus_h2_hpack_context_destroy(decoder);
    janus_h2_hpack_context_destroy(encoder);
    return result;
}

void janus_h2_client_response_init(janus_h2_client_response_t *response, janus_pool_t *pool) {
    if (response == NULL) {
        return;
    }
    memset(response, 0, sizeof(*response));
    janus_http_headers_init(&response->headers, pool);
    janus_http_headers_init(&response->trailers, pool);
    (void)janus_buffer_init(&response->body, 4096);
}

void janus_h2_client_response_destroy(janus_h2_client_response_t *response) {
    if (response == NULL) {
        return;
    }
    janus_buffer_free(&response->body);
    memset(response, 0, sizeof(*response));
}
