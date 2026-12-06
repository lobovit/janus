#include "janus/http/h2_response.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/http/headers.h"

static int janus_h2_response_append_frame(janus_buffer_t *output, uint8_t type, uint8_t flags,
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

bool janus_h2_header_fields_valid(const janus_h2_header_field_t *fields, size_t count) {
    size_t index;

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &fields[index];
        size_t name_index;

        if (field->name == NULL || field->name_len == 0 || field->name[0] == ':') {
            return false;
        }
        if (!janus_http_header_name_valid(field->name, field->name_len, false) ||
            !janus_http_header_value_valid(field->value, field->value_len)) {
            return false;
        }
        for (name_index = 0; name_index < field->name_len; name_index++) {
            unsigned char ch = (unsigned char)field->name[name_index];

            if (ch >= 'A' && ch <= 'Z') {
                return false;
            }
        }
        if (janus_http_header_name_equals(field->name, field->name_len, "connection") ||
            janus_http_header_name_equals(field->name, field->name_len, "keep-alive") ||
            janus_http_header_name_equals(field->name, field->name_len, "proxy-connection") ||
            janus_http_header_name_equals(field->name, field->name_len, "transfer-encoding") ||
            janus_http_header_name_equals(field->name, field->name_len, "upgrade")) {
            return false;
        }
    }
    return true;
}

int janus_h2_response_status_parse(const janus_h2_header_field_t *field, int *status) {
    int parsed = 0;
    size_t index;

    if (field == NULL || status == NULL || field->name_len != 7 ||
        memcmp(field->name, ":status", 7) != 0 || field->value_len != 3) {
        return -EINVAL;
    }
    for (index = 0; index < field->value_len; index++) {
        if (field->value[index] < '0' || field->value[index] > '9') {
            return -EINVAL;
        }
        parsed = parsed * 10 + (field->value[index] - '0');
    }
    if (parsed < 100 || parsed > 599 || parsed == 101) {
        return -EINVAL;
    }
    if (parsed < 200 && parsed != 100 && parsed != 103) {
        return -EINVAL;
    }
    *status = parsed;
    return 0;
}

static int janus_h2_response_send_header_block(janus_h2_response_t *response,
                                               const unsigned char *block, size_t length,
                                               bool end_stream, janus_error_t *error) {
    uint8_t flags = 0;
    size_t offset = 0;
    int result;

    if (end_stream) {
        flags |= JANUS_H2_FLAG_END_STREAM;
    }
    if (length == 0) {
        return janus_h2_response_append_frame(response->output, JANUS_H2_FRAME_HEADERS,
                                              (uint8_t)(flags | JANUS_H2_FLAG_END_HEADERS),
                                              response->stream_id, NULL, 0);
    }
    do {
        size_t chunk = length - offset;
        uint8_t frame_flags = offset == 0 ? flags : 0;
        uint8_t type = offset == 0 ? JANUS_H2_FRAME_HEADERS : JANUS_H2_FRAME_CONTINUATION;

        if (chunk > response->max_frame_size) {
            chunk = response->max_frame_size;
        }
        if (offset + chunk == length) {
            frame_flags |= JANUS_H2_FLAG_END_HEADERS;
        }
        result = janus_h2_response_append_frame(response->output, type, frame_flags,
                                                response->stream_id, block + offset, chunk);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to write HTTP/2 header block");
            return result;
        }
        offset += chunk;
    } while (offset < length);
    return 0;
}

int janus_h2_response_init(janus_h2_response_t *response, janus_h2_hpack_context_t *hpack,
                           janus_buffer_t *output, uint32_t stream_id, uint32_t max_frame_size) {
    if (response == NULL || hpack == NULL || output == NULL || stream_id == 0 ||
        stream_id > 0x7fffffffu || max_frame_size == 0 || max_frame_size > 0xffffffu) {
        return -EINVAL;
    }
    memset(response, 0, sizeof(*response));
    if (janus_buffer_init(&response->pending, 1024) != 0) {
        return -ENOMEM;
    }
    response->hpack = hpack;
    response->output = output;
    response->stream_id = stream_id;
    response->max_frame_size = max_frame_size;
    response->pending_initialized = true;
    return 0;
}

void janus_h2_response_destroy(janus_h2_response_t *response) {
    if (response == NULL) {
        return;
    }
    janus_buffer_free(&response->pending);
    memset(response, 0, sizeof(*response));
}

void janus_h2_response_set_windows(janus_h2_response_t *response, int64_t *connection_window,
                                   int64_t *stream_window) {
    if (response == NULL) {
        return;
    }
    response->connection_window = connection_window;
    response->stream_window = stream_window;
    (void)janus_h2_response_flush(response, NULL);
}

int janus_h2_response_flush(janus_h2_response_t *response, janus_error_t *error) {
    int result;

    if (response == NULL || !response->pending_initialized) {
        return -EINVAL;
    }
    while (!response->ended && janus_buffer_length(&response->pending) != 0) {
        size_t chunk = janus_buffer_length(&response->pending);
        int64_t available = (int64_t)response->max_frame_size;
        bool last;
        uint8_t flags = 0;

        if (response->connection_window != NULL && *response->connection_window < available) {
            available = *response->connection_window;
        }
        if (response->stream_window != NULL && *response->stream_window < available) {
            available = *response->stream_window;
        }
        if (available <= 0) {
            return 0;
        }
        if ((int64_t)chunk > available) {
            chunk = (size_t)available;
        }
        last = chunk == janus_buffer_length(&response->pending);
        if (last && response->pending_end_stream) {
            flags = JANUS_H2_FLAG_END_STREAM;
        }
        result = janus_h2_response_append_frame(response->output, JANUS_H2_FRAME_DATA, flags,
                                                response->stream_id,
                                                janus_buffer_const_data(&response->pending), chunk);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to write HTTP/2 DATA");
            return result;
        }
        janus_buffer_consume(&response->pending, chunk);
        if (response->connection_window != NULL) {
            *response->connection_window -= (int64_t)chunk;
        }
        if (response->stream_window != NULL) {
            *response->stream_window -= (int64_t)chunk;
        }
        if (last && response->pending_end_stream) {
            response->ended = true;
        }
    }
    if (!response->ended && response->pending_end_stream &&
        janus_buffer_length(&response->pending) == 0) {
        result =
            janus_h2_response_append_frame(response->output, JANUS_H2_FRAME_DATA,
                                           JANUS_H2_FLAG_END_STREAM, response->stream_id, NULL, 0);
        if (result != 0) {
            JANUS_ERROR_SET(error, result, "failed to write HTTP/2 DATA");
            return result;
        }
        response->ended = true;
    }
    return 0;
}

int janus_h2_response_send_headers(janus_h2_response_t *response, int status,
                                   const janus_h2_header_field_t *fields, size_t count,
                                   bool end_stream, janus_error_t *error) {
    char status_text[4];
    janus_h2_header_field_t *all;
    janus_buffer_t block;
    size_t status_len;
    int result;

    if (response == NULL || response->ended || response->headers_sent || status < 100 ||
        status > 999 || (count != 0 && fields == NULL) ||
        !janus_h2_header_fields_valid(fields, count)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 response headers");
        return -EINVAL;
    }
    if (count > SIZE_MAX / sizeof(*all) - 1u) {
        JANUS_ERROR_SET(error, -E2BIG, "too many HTTP/2 response headers");
        return -E2BIG;
    }
    status_len = (size_t)snprintf(status_text, sizeof(status_text), "%d", status);
    all = (janus_h2_header_field_t *)malloc((count + 1u) * sizeof(*all));
    if (all == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 response headers");
        return -ENOMEM;
    }
    all[0].name = ":status";
    all[0].name_len = 7;
    all[0].value = status_text;
    all[0].value_len = status_len;
    if (count != 0) {
        memcpy(all + 1, fields, count * sizeof(*fields));
    }
    if (janus_buffer_init(&block, 128) != 0) {
        free(all);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 response headers");
        return -ENOMEM;
    }
    result = janus_h2_hpack_encode_context(response->hpack, all, count + 1u, &block);
    free(all);
    if (result == 0) {
        result =
            janus_h2_response_send_header_block(response, janus_buffer_const_data(&block),
                                                janus_buffer_length(&block), end_stream, error);
    } else {
        JANUS_ERROR_SET(error, result, "failed to encode HTTP/2 response headers");
    }
    janus_buffer_free(&block);
    if (result != 0) {
        return result;
    }
    response->headers_sent = true;
    if (end_stream) {
        response->ended = true;
    }
    return 0;
}

int janus_h2_response_write_data(janus_h2_response_t *response, const void *data, size_t length,
                                 bool end_stream, janus_error_t *error) {
    if (response == NULL || !response->headers_sent || response->ended ||
        (length != 0 && data == NULL)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 response data");
        return -EINVAL;
    }
    if (length != 0) {
        int result = janus_buffer_append(&response->pending, data, length);

        if (result != 0) {
            JANUS_ERROR_SET(error, result, "out of memory buffering HTTP/2 response data");
            return result;
        }
    }
    if (end_stream) {
        response->pending_end_stream = true;
    }
    return janus_h2_response_flush(response, error);
}
int janus_h2_response_end(janus_h2_response_t *response, const janus_h2_header_field_t *trailers,
                          size_t count, janus_error_t *error) {
    janus_buffer_t block;
    int result;

    if (response == NULL || !response->headers_sent || response->ended ||
        (count != 0 && trailers == NULL) || !janus_h2_header_fields_valid(trailers, count)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid HTTP/2 response trailers");
        return -EINVAL;
    }
    if (count == 0) {
        return janus_h2_response_write_data(response, NULL, 0, true, error);
    }
    result = janus_h2_response_flush(response, error);
    if (result != 0) {
        return result;
    }
    if (!response->ended && janus_buffer_length(&response->pending) != 0) {
        JANUS_ERROR_SET(error, -EAGAIN, "HTTP/2 response data pending flow-control window");
        return -EAGAIN;
    }
    if (janus_buffer_init(&block, 128) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding HTTP/2 trailers");
        return -ENOMEM;
    }
    result = janus_h2_hpack_encode_context(response->hpack, trailers, count, &block);
    if (result == 0) {
        result = janus_h2_response_send_header_block(response, janus_buffer_const_data(&block),
                                                     janus_buffer_length(&block), true, error);
    } else {
        JANUS_ERROR_SET(error, result, "failed to encode HTTP/2 trailers");
    }
    janus_buffer_free(&block);
    if (result != 0) {
        return result;
    }
    response->ended = true;
    return 0;
}
