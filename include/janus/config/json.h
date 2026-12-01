/*
 * json.h - Strict JSON parser and canonical writer.
 *
 * The parser enforces depth, byte, string and value limits, rejects duplicate
 * object keys, rejects raw control bytes, validates escapes and surrogate
 * pairs, and never allocates beyond the configured limits. Values are
 * allocated from a caller-provided pool and are immutable after parsing.
 */
#ifndef JANUS_CONFIG_JSON_H
#define JANUS_CONFIG_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/core/mem_pool.h"

typedef enum janus_json_type {
    JANUS_JSON_NULL = 0,
    JANUS_JSON_BOOL,
    JANUS_JSON_INTEGER,
    JANUS_JSON_NUMBER,
    JANUS_JSON_STRING,
    JANUS_JSON_ARRAY,
    JANUS_JSON_OBJECT,
} janus_json_type_t;

typedef struct janus_json_value janus_json_value_t;

typedef struct janus_json_member {
    struct janus_json_member *next;
    const char *key;
    size_t key_len;
    janus_json_value_t *value;
} janus_json_member_t;

struct janus_json_value {
    janus_json_type_t type;
    union {
        bool boolean;
        int64_t integer;
        double number;
        struct {
            const char *data;
            size_t length;
        } string;
        struct {
            janus_json_value_t **items;
            size_t count;
        } array;
        struct {
            janus_json_member_t *head;
            size_t count;
        } object;
    } as;
};

typedef struct janus_json_limits {
    size_t max_depth;
    size_t max_bytes;
    size_t max_string;
    size_t max_values;
    bool reject_duplicate_keys;
} janus_json_limits_t;

void janus_json_limits_defaults(janus_json_limits_t *limits);

int janus_json_parse(janus_pool_t *pool, const char *data, size_t length,
                     const janus_json_limits_t *limits, janus_json_value_t **out,
                     janus_error_t *error);

int janus_json_write(const janus_json_value_t *value, janus_buffer_t *output, bool pretty);
int janus_json_write_string(janus_buffer_t *output, const char *data, size_t length);

const janus_json_value_t *janus_json_object_get(const janus_json_value_t *object, const char *key,
                                                size_t key_len);
const janus_json_value_t *janus_json_object_get_cstr(const janus_json_value_t *object,
                                                     const char *key);
const janus_json_value_t *janus_json_array_get(const janus_json_value_t *array, size_t index);
size_t janus_json_array_count(const janus_json_value_t *array);
size_t janus_json_object_count(const janus_json_value_t *object);
const janus_json_member_t *janus_json_object_first(const janus_json_value_t *object);

bool janus_json_get_bool(const janus_json_value_t *value, bool *out);
bool janus_json_get_int(const janus_json_value_t *value, int64_t *out);
bool janus_json_get_string(const janus_json_value_t *value, const char **out, size_t *out_len);

#endif /* JANUS_CONFIG_JSON_H */
