#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/core/buffer.h"
#include "janus/http/h2.h"
#include "janus/http/h2_response.h"

static int jt_h2_response_next(const janus_buffer_t *output, size_t *offset,
                               janus_h2_frame_header_t *header) {
    size_t available = janus_buffer_length(output);

    if (*offset > available || available - *offset < 9u) {
        return -EINVAL;
    }
    if (janus_h2_frame_header_parse(janus_buffer_const_data(output) + *offset, available - *offset,
                                    0xffffffu, header) != 0) {
        return -EINVAL;
    }
    if (available - *offset < (size_t)header->length + 9u) {
        return -EINVAL;
    }
    return 0;
}

int test_h2_response_headers_and_data(void) {
    janus_h2_header_field_t fields[] = {
        {"content-type", 12, "text/plain", 10},
    };
    janus_h2_header_field_t decoded[8];
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_h2_response_t response;
    janus_h2_frame_header_t header;
    janus_buffer_t output;
    janus_error_t error;
    size_t count = 0;
    size_t consumed = 0;
    size_t offset = 0;
    const unsigned char *block;

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&decoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 256), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_init(&response, encoder, &output, 1, 16384), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_send_headers(&response, 200, fields, 1, false, &error), 0);
    JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_HEADERS);
    JT_ASSERT_EQ_U64(header.stream_id, 1);
    JT_ASSERT_EQ_U64(header.flags, JANUS_H2_FLAG_END_HEADERS);
    block = janus_buffer_const_data(&output) + offset + 9u;
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(decoder, block, header.length, decoded, 8,
                                                   &count, &consumed, 65536),
                     0);
    JT_ASSERT_EQ_U64(count, 2);
    JT_ASSERT_EQ_U64(decoded[0].name_len, 7);
    JT_ASSERT(memcmp(decoded[0].name, ":status", 7) == 0);
    JT_ASSERT_EQ_U64(decoded[0].value_len, 3);
    JT_ASSERT(memcmp(decoded[0].value, "200", 3) == 0);
    JT_ASSERT_EQ_U64(decoded[1].name_len, 12);
    JT_ASSERT(memcmp(decoded[1].name, "content-type", 12) == 0);
    offset += header.length + 9u;

    JT_ASSERT_EQ_I64(janus_h2_response_write_data(&response, "hello", 5, true, &error), 0);
    JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_DATA);
    JT_ASSERT_EQ_U64(header.flags, JANUS_H2_FLAG_END_STREAM);
    JT_ASSERT_EQ_U64(header.length, 5);
    JT_ASSERT(memcmp(janus_buffer_const_data(&output) + offset + 9u, "hello", 5) == 0);
    JT_ASSERT(response.ended);
    JT_ASSERT_EQ_I64(janus_h2_response_write_data(&response, "x", 1, false, &error), -EINVAL);
    janus_h2_response_destroy(&response);
    janus_buffer_free(&output);
    janus_h2_hpack_context_destroy(decoder);
    janus_h2_hpack_context_destroy(encoder);
    return 0;
}

int test_h2_response_continuation_and_trailers(void) {
    const char *large_value =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-extra";
    janus_h2_header_field_t fields[] = {
        {"x-large", 7, large_value, strlen(large_value)},
    };
    janus_h2_header_field_t trailers[] = {
        {"x-trailer", 9, "v", 1},
    };
    janus_h2_header_field_t decoded[8];
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_h2_response_t response;
    janus_h2_frame_header_t header;
    janus_buffer_t output;
    janus_buffer_t block;
    janus_error_t error;
    size_t count = 0;
    size_t consumed = 0;
    size_t offset = 0;
    bool saw_headers = false;
    bool saw_end_headers = false;

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&decoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 512), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&block, 512), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_init(&response, encoder, &output, 3, 16), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_send_headers(&response, 200, fields, 1, false, &error), 0);
    while (offset < janus_buffer_length(&output)) {
        JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
        if (!saw_headers) {
            JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_HEADERS);
            JT_ASSERT((header.flags & JANUS_H2_FLAG_END_HEADERS) == 0);
            saw_headers = true;
        } else {
            JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_CONTINUATION);
        }
        JT_ASSERT_EQ_I64(janus_buffer_append(&block, janus_buffer_const_data(&output) + offset + 9u,
                                             header.length),
                         0);
        if ((header.flags & JANUS_H2_FLAG_END_HEADERS) != 0) {
            saw_end_headers = true;
        }
        offset += header.length + 9u;
    }
    JT_ASSERT(saw_headers);
    JT_ASSERT(saw_end_headers);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(decoder, janus_buffer_const_data(&block),
                                                   janus_buffer_length(&block), decoded, 8, &count,
                                                   &consumed, 65536),
                     0);
    JT_ASSERT_EQ_U64(count, 2);
    JT_ASSERT_EQ_U64(decoded[1].value_len, strlen(large_value));
    JT_ASSERT(memcmp(decoded[1].value, large_value, strlen(large_value)) == 0);

    JT_ASSERT_EQ_I64(janus_h2_response_write_data(&response, "x", 1, false, &error), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_end(&response, trailers, 1, &error), 0);
    while (offset < janus_buffer_length(&output)) {
        JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
        if (header.type == JANUS_H2_FRAME_HEADERS &&
            (header.flags & JANUS_H2_FLAG_END_STREAM) != 0) {
            JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(
                                 decoder, janus_buffer_const_data(&output) + offset + 9u,
                                 header.length, decoded, 8, &count, &consumed, 65536),
                             0);
            JT_ASSERT_EQ_U64(count, 1);
            JT_ASSERT_EQ_U64(decoded[0].name_len, 9);
            JT_ASSERT(memcmp(decoded[0].name, "x-trailer", 9) == 0);
            break;
        }
        offset += header.length + 9u;
    }
    JT_ASSERT(response.ended);
    janus_buffer_free(&block);
    janus_h2_response_destroy(&response);
    janus_buffer_free(&output);
    janus_h2_hpack_context_destroy(decoder);
    janus_h2_hpack_context_destroy(encoder);
    return 0;
}

int test_h2_response_flow_control(void) {
    janus_h2_header_field_t fields[] = {
        {"content-type", 12, "text/plain", 10},
    };
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_response_t response;
    janus_h2_frame_header_t header;
    janus_buffer_t output;
    janus_error_t error;
    int64_t connection_window = 5;
    int64_t stream_window = 5;
    size_t offset = 0;

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 256), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_init(&response, encoder, &output, 1, 16384), 0);
    JT_ASSERT_EQ_I64(janus_h2_response_send_headers(&response, 200, fields, 1, false, &error), 0);
    JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
    offset += header.length + 9u;
    janus_h2_response_set_windows(&response, &connection_window, &stream_window);
    JT_ASSERT_EQ_I64(janus_h2_response_write_data(&response, "0123456789", 10, true, &error), 0);
    JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_DATA);
    JT_ASSERT_EQ_U64(header.length, 5);
    JT_ASSERT_EQ_U64(header.flags, 0);
    JT_ASSERT_EQ_I64(connection_window, 0);
    JT_ASSERT_EQ_I64(stream_window, 0);
    JT_ASSERT(response.ended == false);
    offset += header.length + 9u;
    connection_window = 100;
    stream_window = 100;
    JT_ASSERT_EQ_I64(janus_h2_response_flush(&response, &error), 0);
    JT_ASSERT_EQ_I64(jt_h2_response_next(&output, &offset, &header), 0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_DATA);
    JT_ASSERT_EQ_U64(header.length, 5);
    JT_ASSERT_EQ_U64(header.flags, JANUS_H2_FLAG_END_STREAM);
    JT_ASSERT(memcmp(janus_buffer_const_data(&output) + offset + 9u, "56789", 5) == 0);
    JT_ASSERT(response.ended);
    JT_ASSERT_EQ_I64(connection_window, 95);
    JT_ASSERT_EQ_I64(stream_window, 95);
    janus_h2_response_destroy(&response);
    janus_buffer_free(&output);
    janus_h2_hpack_context_destroy(encoder);
    return 0;
}

int test_h2_response_field_validation(void) {
    static const janus_h2_header_field_t valid = {"x-test", 6, "value", 5};
    static const janus_h2_header_field_t uppercase = {"X-Test", 6, "value", 5};
    static const janus_h2_header_field_t leading = {"x-test", 6, " value", 6};
    static const janus_h2_header_field_t control = {"x-test", 6,
                                                    "a\x01"
                                                    "b",
                                                    3};
    static const janus_h2_header_field_t connection = {"connection", 10, "close", 5};
    static const janus_h2_header_field_t bad_name = {"x test", 6, "value", 5};
    janus_h2_header_field_t status = {":status", 7, "200", 3};
    int parsed = 0;

    JT_ASSERT(janus_h2_header_fields_valid(&valid, 1));
    JT_ASSERT(!janus_h2_header_fields_valid(&uppercase, 1));
    JT_ASSERT(!janus_h2_header_fields_valid(&leading, 1));
    JT_ASSERT(!janus_h2_header_fields_valid(&control, 1));
    JT_ASSERT(!janus_h2_header_fields_valid(&connection, 1));
    JT_ASSERT(!janus_h2_header_fields_valid(&bad_name, 1));

    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), 0);
    JT_ASSERT_EQ_I64(parsed, 200);
    status.value = "103";
    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), 0);
    JT_ASSERT_EQ_I64(parsed, 103);
    status.value = "100";
    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), 0);
    status.value = "101";
    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), -EINVAL);
    status.value = "102";
    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), -EINVAL);
    status.value = "600";
    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), -EINVAL);
    status.value = "20";
    status.value_len = 2;
    JT_ASSERT_EQ_I64(janus_h2_response_status_parse(&status, &parsed), -EINVAL);
    return 0;
}
