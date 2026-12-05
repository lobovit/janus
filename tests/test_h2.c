#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/core/buffer.h"
#include "janus/http/h2.h"

int test_h2_frame_header(void) {
    janus_h2_frame_header_t header;
    janus_h2_frame_header_t parsed;
    unsigned char bytes[9];
    unsigned char input[9] = {0, 0, 5, JANUS_H2_FRAME_HEADERS, JANUS_H2_FLAG_END_HEADERS, 0,
                              0, 0, 1};

    JT_ASSERT(
        janus_h2_preface_matches((const unsigned char *)JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN));
    JT_ASSERT(!janus_h2_preface_matches((const unsigned char *)"PRI * HTTP/1.1", 14));

    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(input, sizeof(input), 16384, &parsed), 0);
    JT_ASSERT_EQ_U64(parsed.length, 5);
    JT_ASSERT_EQ_I64(parsed.type, JANUS_H2_FRAME_HEADERS);
    JT_ASSERT_EQ_I64(parsed.flags, JANUS_H2_FLAG_END_HEADERS);
    JT_ASSERT_EQ_U64(parsed.stream_id, 1);

    header.length = 5;
    header.type = JANUS_H2_FRAME_HEADERS;
    header.flags = JANUS_H2_FLAG_END_HEADERS;
    header.stream_id = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_header_encode(&header, bytes), 0);
    JT_ASSERT_MEM_EQ(bytes, input, sizeof(input));
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(input, sizeof(input), 4, &parsed), -E2BIG);
    return 0;
}

int test_h2_hpack(void) {
    static const unsigned char static_indexed[] = {0x82};
    static const unsigned char literal_path[] = {0x04, 0x02, '/', 'x'};
    static const unsigned char huffman_header[] = {
        0x00, 0x03, 'x', '-', 'h', 0x89, 0x25, 0xa8, 0x49, 0xe9, 0x5a, 0x72, 0x8e, 0x42, 0xd9,
    };
    janus_h2_header_field_t fields[8];
    janus_h2_header_field_t custom = {"x-test", 6, "1", 1};
    janus_buffer_t encoded;
    size_t count = 0;
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(janus_h2_hpack_decode(static_indexed, sizeof(static_indexed), fields, 8,
                                           &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 1);
    JT_ASSERT_EQ_U64(fields[0].name_len, 7);
    JT_ASSERT_MEM_EQ(fields[0].name, ":method", 7);
    JT_ASSERT_EQ_U64(fields[0].value_len, 3);
    JT_ASSERT_MEM_EQ(fields[0].value, "GET", 3);

    JT_ASSERT_EQ_I64(janus_h2_hpack_decode(literal_path, sizeof(literal_path), fields, 8, &count,
                                           &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 1);
    JT_ASSERT_EQ_U64(fields[0].name_len, 5);
    JT_ASSERT_MEM_EQ(fields[0].name, ":path", 5);
    JT_ASSERT_EQ_U64(fields[0].value_len, 2);
    JT_ASSERT_MEM_EQ(fields[0].value, "/x", 2);

    JT_ASSERT_EQ_I64(janus_h2_hpack_decode(huffman_header, sizeof(huffman_header), fields, 8,
                                           &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(fields[0].value_len, 13);
    JT_ASSERT_MEM_EQ(fields[0].value, "custom-header", 13);

    JT_ASSERT_EQ_I64(janus_buffer_init(&encoded, 64), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_encode(&fields[0], 0, &encoded), 0);
    fields[0] = (janus_h2_header_field_t){":method", 7, "GET", 3};
    JT_ASSERT_EQ_I64(janus_h2_hpack_encode(fields, 1, &encoded), 0);
    JT_ASSERT_EQ_U64(janus_buffer_length(&encoded), 1);
    JT_ASSERT_EQ_I64(janus_buffer_const_data(&encoded)[0], 0x82);

    janus_buffer_clear(&encoded);
    JT_ASSERT_EQ_I64(janus_h2_hpack_encode(&custom, 1, &encoded), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode(janus_buffer_const_data(&encoded),
                                           janus_buffer_length(&encoded), fields, 8, &count,
                                           &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 1);
    JT_ASSERT_EQ_U64(fields[0].name_len, 6);
    JT_ASSERT_MEM_EQ(fields[0].name, "x-test", 6);
    JT_ASSERT_EQ_U64(fields[0].value_len, 1);
    JT_ASSERT_MEM_EQ(fields[0].value, "1", 1);
    janus_buffer_free(&encoded);
    return 0;
}

int test_h2_hpack_dynamic(void) {
    static const unsigned char add_field[] = {0x40, 0x06, 'x', '-', 't', 'e', 's', 't', 0x01, '1'};
    static const unsigned char dynamic_index[] = {0xbe};
    janus_h2_hpack_context_t *context = NULL;
    janus_h2_header_field_t fields[4];
    size_t count = 0;
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&context, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, add_field, sizeof(add_field), fields, 4,
                                                   &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 1);
    JT_ASSERT_MEM_EQ(fields[0].name, "x-test", 6);
    JT_ASSERT_MEM_EQ(fields[0].value, "1", 1);

    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, dynamic_index, sizeof(dynamic_index),
                                                   fields, 4, &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 1);
    JT_ASSERT_MEM_EQ(fields[0].name, "x-test", 6);
    JT_ASSERT_MEM_EQ(fields[0].value, "1", 1);
    janus_h2_hpack_context_destroy(context);
    return 0;
}

int test_h2_hpack_rfc7541(void) {
    static const unsigned char first[] = {0x82, 0x86, 0x84, 0x41, 0x8c, 0xf1, 0xe3, 0xc2, 0xe5,
                                          0xf2, 0x3a, 0x6b, 0xa0, 0xab, 0x90, 0xf4, 0xff};
    static const unsigned char second[] = {0x82, 0x86, 0x84, 0xbe, 0x58, 0x86,
                                           0xa8, 0xeb, 0x10, 0x64, 0x9c, 0xbf};
    static const unsigned char third[] = {0x82, 0x86, 0x84, 0xbf, 0xbe, 0x40, 0x88, 0x25, 0xa8,
                                          0x49, 0xe9, 0x5b, 0xa9, 0x7d, 0x7f, 0x89, 0x25, 0xa8,
                                          0x49, 0xe9, 0x5b, 0xb8, 0xe8, 0xb4, 0xbf};
    janus_h2_hpack_context_t *context = NULL;
    janus_h2_header_field_t fields[8];
    size_t count = 0;
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&context, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, first, sizeof(first), fields, 8, &count,
                                                   &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 4);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, second, sizeof(second), fields, 8,
                                                   &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 5);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, third, sizeof(third), fields, 8, &count,
                                                   &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 6);
    JT_ASSERT_MEM_EQ(fields[5].name, "custom-key", 10);
    JT_ASSERT_MEM_EQ(fields[5].value, "custom-value", 12);
    janus_h2_hpack_context_destroy(context);
    return 0;
}

int test_h2_hpack_limits(void) {
    static const unsigned char repeated[] = {0x82, 0x82, 0x82, 0x82, 0x82, 0x82};
    static const unsigned char first_entry[] = {0x40, 0x03, 'x', '-', 'a', 0x01, '1'};
    static const unsigned char second_entry[] = {0x40, 0x03, 'x', '-', 'b', 0x01, '2'};
    static const unsigned char old_dynamic[] = {0xbf};
    static const unsigned char oversized_update[] = {0x3f, 0x45};
    janus_h2_hpack_context_t *context = NULL;
    janus_h2_header_field_t fields[8];
    size_t count = 0;
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(
        janus_h2_hpack_decode(repeated, sizeof(repeated), fields, 8, &count, &consumed, 64),
        -E2BIG);

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&context, 64), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, first_entry, sizeof(first_entry),
                                                   fields, 8, &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, second_entry, sizeof(second_entry),
                                                   fields, 8, &count, &consumed, 4096),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, old_dynamic, sizeof(old_dynamic),
                                                   fields, 8, &count, &consumed, 4096),
                     -EINVAL);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(context, oversized_update,
                                                   sizeof(oversized_update), fields, 8, &count,
                                                   &consumed, 4096),
                     -EINVAL);
    janus_h2_hpack_context_destroy(context);
    return 0;
}

int test_h2_hpack_encode_context(void) {
    janus_h2_hpack_context_t *encoder = NULL;
    janus_h2_hpack_context_t *decoder = NULL;
    janus_h2_header_field_t input[2] = {
        {":method", 7, "GET", 3},
        {"x-test", 6, "value", 5},
    };
    janus_h2_header_field_t output[4];
    janus_buffer_t encoded;
    size_t count = 0;
    size_t consumed = 0;

    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&decoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&encoded, 64), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(encoder, input, 2, &encoded), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(decoder, janus_buffer_const_data(&encoded),
                                                   janus_buffer_length(&encoded), output, 4, &count,
                                                   &consumed, 4096),
                     0);
    JT_ASSERT_EQ_U64(count, 2);
    JT_ASSERT_MEM_EQ(output[0].name, ":method", 7);
    JT_ASSERT_MEM_EQ(output[0].value, "GET", 3);
    JT_ASSERT_MEM_EQ(output[1].name, "x-test", 6);
    JT_ASSERT_MEM_EQ(output[1].value, "value", 5);

    {
        static const janus_h2_header_field_t invalid_value = {"x-test", 6, "a\r\nb", 4};
        static const janus_h2_header_field_t leading_space = {"x-test", 6, " value", 6};
        static const janus_h2_header_field_t uppercase_name = {"X-Test", 6, "value", 5};
        static const janus_h2_header_field_t invalid_name = {"x test", 6, "value", 5};

        janus_buffer_clear(&encoded);
        JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(encoder, &invalid_value, 1, &encoded),
                         -EINVAL);
        JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(encoder, &leading_space, 1, &encoded),
                         -EINVAL);
        JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(encoder, &uppercase_name, 1, &encoded),
                         -EINVAL);
        JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(encoder, &invalid_name, 1, &encoded),
                         -EINVAL);
    }

    janus_buffer_free(&encoded);
    janus_h2_hpack_context_destroy(decoder);
    janus_h2_hpack_context_destroy(encoder);
    return 0;
}

int test_h2_settings(void) {
    static const unsigned char payload[] = {
        0x00, 0x01, 0x00, 0x00, 0x10, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x03, 0x00, 0x00, 0x00, 0x80, 0x00, 0x04, 0x00, 0x00, 0xff, 0xff,
        0x00, 0x05, 0x00, 0x00, 0x40, 0x00, 0x00, 0x06, 0x00, 0x00, 0x80, 0x00,
    };
    static const unsigned char bad_frame[] = {0x00, 0x05, 0x00, 0x00, 0x00, 0x64};
    janus_h2_settings_t settings;
    janus_h2_settings_t parsed;
    janus_buffer_t encoded;

    janus_h2_settings_defaults(&settings);
    JT_ASSERT_EQ_U64(settings.header_table_size, 4096);
    JT_ASSERT_EQ_U64(settings.initial_window_size, 65535);
    JT_ASSERT_EQ_U64(settings.max_frame_size, 16384);
    JT_ASSERT(!settings.has_enable_push);

    JT_ASSERT_EQ_I64(janus_h2_settings_parse(payload, sizeof(payload), &parsed), 0);
    JT_ASSERT(parsed.has_header_table_size);
    JT_ASSERT_EQ_U64(parsed.header_table_size, 4096);
    JT_ASSERT(parsed.has_enable_push);
    JT_ASSERT(parsed.enable_push);
    JT_ASSERT(parsed.has_max_concurrent_streams);
    JT_ASSERT_EQ_U64(parsed.max_concurrent_streams, 128);
    JT_ASSERT(parsed.has_initial_window_size);
    JT_ASSERT_EQ_U64(parsed.initial_window_size, 65535);
    JT_ASSERT(parsed.has_max_frame_size);
    JT_ASSERT_EQ_U64(parsed.max_frame_size, 16384);
    JT_ASSERT(parsed.has_max_header_list_size);
    JT_ASSERT_EQ_U64(parsed.max_header_list_size, 32768);

    JT_ASSERT_EQ_I64(janus_buffer_init(&encoded, 64), 0);
    JT_ASSERT_EQ_I64(janus_h2_settings_encode(&parsed, &encoded), 0);
    JT_ASSERT_EQ_U64(janus_buffer_length(&encoded), sizeof(payload));
    JT_ASSERT_EQ_I64(janus_h2_settings_parse(janus_buffer_const_data(&encoded),
                                             janus_buffer_length(&encoded), &settings),
                     0);
    JT_ASSERT_EQ_U64(settings.max_concurrent_streams, 128);
    janus_buffer_free(&encoded);

    JT_ASSERT_EQ_I64(janus_h2_settings_parse(bad_frame, sizeof(bad_frame), &parsed), -EINVAL);
    JT_ASSERT_EQ_I64(janus_h2_settings_parse(payload, sizeof(payload) - 1u, &parsed), -EINVAL);
    return 0;
}

int test_h2_preface_and_frames(void) {
    janus_h2_frame_header_t header;
    size_t offset = 0;
    bool complete = false;
    unsigned char window[4] = {0, 0, 0, 1};
    unsigned char zero_window[4] = {0, 0, 0, 0};
    unsigned char padding[2] = {0x01, 0x00};

    JT_ASSERT_EQ_I64(janus_h2_preface_feed(&offset, (const unsigned char *)"PRI * ", 6, &complete),
                     0);
    JT_ASSERT(!complete);
    JT_ASSERT_EQ_I64(janus_h2_preface_feed(&offset,
                                           (const unsigned char *)"HTTP/2.0\r\n\r\nSM\r\n\r\n", 18,
                                           &complete),
                     0);
    JT_ASSERT(complete);
    JT_ASSERT_EQ_U64(offset, JANUS_H2_PREFACE_LEN);

    offset = 0;
    JT_ASSERT_EQ_I64(janus_h2_preface_feed(&offset, (const unsigned char *)"PRI X", 5, &complete),
                     -EINVAL);

    header.length = 0;
    header.type = JANUS_H2_FRAME_DATA;
    header.flags = 0;
    header.stream_id = 0;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, NULL, 0), -EINVAL);
    header.stream_id = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, NULL, 0), 0);

    header.type = JANUS_H2_FRAME_SETTINGS;
    header.stream_id = 0;
    header.flags = JANUS_H2_FLAG_ACK;
    header.length = 0;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, NULL, 0), 0);
    header.length = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, window, 1), -EINVAL);

    header.type = JANUS_H2_FRAME_WINDOW_UPDATE;
    header.flags = 0;
    header.stream_id = 0;
    header.length = 4;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, zero_window, 4), -EINVAL);
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, window, 4), 0);

    header.type = JANUS_H2_FRAME_HEADERS;
    header.flags = JANUS_H2_FLAG_PADDED;
    header.stream_id = 1;
    header.length = 2;
    padding[0] = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, padding, 2), 0);
    padding[0] = 2;
    JT_ASSERT_EQ_I64(janus_h2_frame_validate(&header, padding, 2), -EINVAL);
    return 0;
}

int test_h2_error_frames(void) {
    janus_buffer_t output;
    janus_h2_frame_header_t header;
    const unsigned char *debug = NULL;
    size_t debug_len = 0;
    uint32_t last_stream_id = 0;
    uint32_t error_code = 0;

    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 64), 0);
    JT_ASSERT_EQ_I64(janus_h2_goaway_encode(&output, 123, JANUS_H2_ERROR_PROTOCOL_ERROR, "x", 1),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_GOAWAY);
    JT_ASSERT_EQ_U64(header.stream_id, 0);
    JT_ASSERT_EQ_U64(header.length, 9);
    JT_ASSERT_EQ_I64(janus_h2_goaway_parse(janus_buffer_const_data(&output) + 9u, header.length,
                                           &last_stream_id, &error_code, &debug, &debug_len),
                     0);
    JT_ASSERT_EQ_U64(last_stream_id, 123);
    JT_ASSERT_EQ_U64(error_code, JANUS_H2_ERROR_PROTOCOL_ERROR);
    JT_ASSERT_EQ_U64(debug_len, 1);
    JT_ASSERT(memcmp(debug, "x", 1) == 0);

    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_rst_stream_encode(&output, 5, JANUS_H2_ERROR_CANCEL), 0);
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384, &header),
                     0);
    JT_ASSERT_EQ_I64(header.type, JANUS_H2_FRAME_RST_STREAM);
    JT_ASSERT_EQ_U64(header.stream_id, 5);
    JT_ASSERT_EQ_U64(header.length, 4);
    JT_ASSERT_EQ_U64(((uint32_t)janus_buffer_const_data(&output)[9] << 24) |
                         ((uint32_t)janus_buffer_const_data(&output)[10] << 16) |
                         ((uint32_t)janus_buffer_const_data(&output)[11] << 8) |
                         (uint32_t)janus_buffer_const_data(&output)[12],
                     JANUS_H2_ERROR_CANCEL);
    JT_ASSERT_EQ_I64(janus_h2_rst_stream_encode(&output, 0, JANUS_H2_ERROR_CANCEL), -EINVAL);
    janus_buffer_free(&output);
    return 0;
}
