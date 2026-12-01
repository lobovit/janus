#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/config/json.h"
#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"

static int jt_json_parse(janus_pool_t *pool, const char *text, janus_json_value_t **value,
                         janus_error_t *error) {
    janus_json_limits_t limits;

    janus_json_limits_defaults(&limits);
    janus_error_clear(error);
    return janus_json_parse(pool, text, strlen(text), &limits, value, error);
}

static bool jt_buffer_contains(const janus_buffer_t *buffer, const char *needle) {
    size_t needle_len = strlen(needle);
    const unsigned char *data = janus_buffer_const_data(buffer);
    size_t length = janus_buffer_length(buffer);
    size_t index;

    if (needle_len == 0) {
        return true;
    }
    if (data == NULL || length < needle_len) {
        return false;
    }
    for (index = 0; index + needle_len <= length; index++) {
        if (memcmp(data + index, needle, needle_len) == 0) {
            return true;
        }
    }
    return false;
}

int test_json_parse_basic(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_json_value_t *value = NULL;
    janus_error_t error;
    const janus_json_value_t *field;
    const char *text;
    size_t text_len;
    int64_t integer;
    bool boolean;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(jt_json_parse(pool,
                                   "{\"name\":\"janus\",\"port\":8080,\"enabled\":true,"
                                   "\"ratio\":1.5,\"list\":[1,2,3],\"nothing\":null}",
                                   &value, &error),
                     0);
    JT_ASSERT_NOT_NULL(value);
    JT_ASSERT_EQ_I64(value->type, JANUS_JSON_OBJECT);
    JT_ASSERT_EQ_U64(janus_json_object_count(value), 6);

    field = janus_json_object_get_cstr(value, "name");
    JT_ASSERT_NOT_NULL(field);
    JT_ASSERT(janus_json_get_string(field, &text, &text_len));
    JT_ASSERT_EQ_U64(text_len, 5);
    JT_ASSERT_MEM_EQ(text, "janus", 5);

    field = janus_json_object_get_cstr(value, "port");
    JT_ASSERT(janus_json_get_int(field, &integer));
    JT_ASSERT_EQ_I64(integer, 8080);

    field = janus_json_object_get_cstr(value, "enabled");
    JT_ASSERT(janus_json_get_bool(field, &boolean));
    JT_ASSERT(boolean);

    field = janus_json_object_get_cstr(value, "ratio");
    JT_ASSERT_NOT_NULL(field);
    JT_ASSERT_EQ_I64(field->type, JANUS_JSON_NUMBER);
    JT_ASSERT(field->as.number > 1.49 && field->as.number < 1.51);

    field = janus_json_object_get_cstr(value, "list");
    JT_ASSERT_EQ_U64(janus_json_array_count(field), 3);
    JT_ASSERT(janus_json_get_int(janus_json_array_get(field, 2), &integer));
    JT_ASSERT_EQ_I64(integer, 3);

    field = janus_json_object_get_cstr(value, "nothing");
    JT_ASSERT_NOT_NULL(field);
    JT_ASSERT_EQ_I64(field->type, JANUS_JSON_NULL);

    janus_pool_destroy(pool);
    return 0;
}

int test_json_errors(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_json_value_t *value = NULL;
    janus_error_t error;
    janus_json_limits_t limits;

    JT_ASSERT_NOT_NULL(pool);

    JT_ASSERT(jt_json_parse(pool, "", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "{\"a\":1,}", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "[1,]", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "{\"a\":1,\"a\":2}", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "01", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "\"\\q\"", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "\"unterminated", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "\"\\ud800\"", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "\"a\nb\"", &value, &error) != 0);
    JT_ASSERT(jt_json_parse(pool, "true false", &value, &error) != 0);

    janus_json_limits_defaults(&limits);
    limits.max_depth = 1;
    JT_ASSERT(janus_json_parse(pool, "[[1]]", 5, &limits, &value, &error) != 0);

    janus_json_limits_defaults(&limits);
    limits.max_bytes = 3;
    JT_ASSERT(janus_json_parse(pool, "1234", 4, &limits, &value, &error) != 0);

    janus_json_limits_defaults(&limits);
    limits.max_string = 2;
    JT_ASSERT(janus_json_parse(pool, "\"abc\"", 5, &limits, &value, &error) != 0);

    janus_json_limits_defaults(&limits);
    limits.max_values = 1;
    JT_ASSERT(janus_json_parse(pool, "[1,2]", 5, &limits, &value, &error) != 0);

    janus_pool_destroy(pool);
    return 0;
}

int test_json_unicode(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_json_value_t *value = NULL;
    janus_error_t error;
    const char *text;
    size_t text_len;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(jt_json_parse(pool, "\"\\u00e1\\u20ac\\ud83d\\ude00\"", &value, &error), 0);
    JT_ASSERT(janus_json_get_string(value, &text, &text_len));
    JT_ASSERT_EQ_U64(text_len, 2u + 3u + 4u);
    JT_ASSERT_MEM_EQ(text, "\xc3\xa1\xe2\x82\xac\xf0\x9f\x98\x80", text_len);

    janus_pool_destroy(pool);
    return 0;
}

int test_json_write(void) {
    janus_pool_t *pool = janus_pool_create(0);
    janus_json_value_t *value = NULL;
    janus_json_value_t *roundtrip = NULL;
    janus_error_t error;
    janus_buffer_t output;
    const char *text;
    size_t text_len;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(
        jt_json_parse(pool, "{\"name\":\"janus\",\"list\":[1,true,null]}", &value, &error), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);
    JT_ASSERT_EQ_I64(janus_json_write(value, &output, true), 0);
    JT_ASSERT(jt_buffer_contains(&output, "\"name\": \"janus\""));

    JT_ASSERT_EQ_I64(janus_json_parse(pool, (const char *)janus_buffer_const_data(&output),
                                      janus_buffer_length(&output), NULL, &roundtrip, &error),
                     0);
    JT_ASSERT_NOT_NULL(roundtrip);

    {
        const janus_json_value_t *field = janus_json_object_get_cstr(roundtrip, "name");

        JT_ASSERT(janus_json_get_string(field, &text, &text_len));
        JT_ASSERT_EQ_U64(text_len, 5);
    }

    janus_buffer_free(&output);
    janus_pool_destroy(pool);
    return 0;
}
