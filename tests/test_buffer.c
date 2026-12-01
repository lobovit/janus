#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "janus/core/buffer.h"

int test_buffer_append(void) {
    janus_buffer_t buffer;

    JT_ASSERT_EQ_I64(janus_buffer_init(&buffer, 0), 0);
    JT_ASSERT_EQ_U64(janus_buffer_length(&buffer), 0);

    JT_ASSERT_EQ_I64(janus_buffer_append_str(&buffer, "hello"), 0);
    JT_ASSERT_EQ_U64(janus_buffer_length(&buffer), 5);
    JT_ASSERT_MEM_EQ(janus_buffer_data(&buffer), "hello", 5);

    JT_ASSERT_EQ_I64(janus_buffer_append_byte(&buffer, '!'), 0);
    JT_ASSERT_MEM_EQ(janus_buffer_data(&buffer), "hello!", 6);

    janus_buffer_free(&buffer);
    return 0;
}

int test_buffer_consume(void) {
    janus_buffer_t buffer;

    JT_ASSERT_EQ_I64(janus_buffer_init(&buffer, 8), 0);
    JT_ASSERT_EQ_I64(janus_buffer_append_str(&buffer, "abcdef"), 0);

    janus_buffer_consume(&buffer, 2);
    JT_ASSERT_EQ_U64(janus_buffer_length(&buffer), 4);
    JT_ASSERT_MEM_EQ(janus_buffer_data(&buffer), "cdef", 4);

    janus_buffer_compact(&buffer);
    JT_ASSERT_MEM_EQ(janus_buffer_data(&buffer), "cdef", 4);

    janus_buffer_consume(&buffer, 100);
    JT_ASSERT_EQ_U64(janus_buffer_length(&buffer), 0);

    janus_buffer_free(&buffer);
    return 0;
}

int test_buffer_alias(void) {
    janus_buffer_t buffer;
    const unsigned char *source;

    JT_ASSERT_EQ_I64(janus_buffer_init(&buffer, 8), 0);
    JT_ASSERT_EQ_I64(janus_buffer_append_str(&buffer, "abcde"), 0);

    source = janus_buffer_data(&buffer);
    JT_ASSERT_EQ_I64(janus_buffer_append(&buffer, source, 5), 0);
    JT_ASSERT_EQ_U64(janus_buffer_length(&buffer), 10);
    JT_ASSERT_MEM_EQ(janus_buffer_data(&buffer), "abcdeabcde", 10);

    janus_buffer_free(&buffer);
    return 0;
}

int test_buffer_overflow(void) {
    janus_buffer_t buffer;

    JT_ASSERT_EQ_I64(janus_buffer_init(&buffer, 16), 0);
    JT_ASSERT_EQ_I64(janus_buffer_append_str(&buffer, "x"), 0);
    JT_ASSERT_EQ_I64(janus_buffer_reserve(&buffer, SIZE_MAX), -EOVERFLOW);

    janus_buffer_free(&buffer);
    return 0;
}
