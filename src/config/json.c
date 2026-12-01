#include "janus/config/json.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    JANUS_JSON_MAX_NUMBER_LEN = 63,
};

typedef struct janus_json_item {
    janus_json_value_t *value;
    struct janus_json_item *next;
} janus_json_item_t;

typedef struct janus_json_parser {
    janus_pool_t *pool;
    const char *data;
    size_t length;
    size_t position;
    size_t depth;
    size_t values;
    janus_json_limits_t limits;
    janus_error_t *error;
} janus_json_parser_t;

void janus_json_limits_defaults(janus_json_limits_t *limits) {
    if (limits == NULL) {
        return;
    }

    limits->max_depth = 64;
    limits->max_bytes = 8u * 1024u * 1024u;
    limits->max_string = 64u * 1024u;
    limits->max_values = 100000;
    limits->reject_duplicate_keys = true;
}

static void janus_json_error(janus_json_parser_t *parser, int code, const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

static void janus_json_error(janus_json_parser_t *parser, int code, const char *format, ...) {
    size_t index;
    size_t line = 1;
    size_t column = 1;
    char detail[160];
    va_list args;

    if (parser->error == NULL) {
        return;
    }

    for (index = 0; index < parser->position && index < parser->length; index++) {
        if (parser->data[index] == '\n') {
            line++;
            column = 1;
        } else {
            column++;
        }
    }

    detail[0] = '\0';
    if (format != NULL) {
        va_start(args, format);
        (void)vsnprintf(detail, sizeof(detail), format, args);
        va_end(args);
    }

    janus_error_set(parser->error, code, __FILE__, __LINE__, "line %zu, column %zu: %s", line,
                    column, detail);
}

static void *janus_json_alloc(janus_json_parser_t *parser, size_t size) {
    void *pointer = janus_pool_alloc(parser->pool, size);
    if (pointer == NULL) {
        janus_json_error(parser, -ENOMEM, "out of memory");
    }
    return pointer;
}

static janus_json_value_t *janus_json_new_value(janus_json_parser_t *parser,
                                                janus_json_type_t type) {
    janus_json_value_t *value;

    if (parser->limits.max_values != SIZE_MAX && parser->values >= parser->limits.max_values) {
        janus_json_error(parser, -E2BIG, "too many values");
        return NULL;
    }

    value = (janus_json_value_t *)janus_pool_calloc(parser->pool, 1, sizeof(*value));
    if (value == NULL) {
        janus_json_error(parser, -ENOMEM, "out of memory");
        return NULL;
    }

    value->type = type;
    parser->values++;
    return value;
}

static void janus_json_skip_ws(janus_json_parser_t *parser) {
    while (parser->position < parser->length) {
        char byte = parser->data[parser->position];

        if (byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n') {
            break;
        }
        parser->position++;
    }
}

static int janus_json_decode_hex4(const char *text, unsigned int *out) {
    unsigned int value = 0;
    size_t index;

    for (index = 0; index < 4; index++) {
        unsigned char byte = (unsigned char)text[index];
        unsigned int digit;

        if (byte >= '0' && byte <= '9') {
            digit = (unsigned int)(byte - '0');
        } else if (byte >= 'a' && byte <= 'f') {
            digit = (unsigned int)(byte - 'a') + 10u;
        } else if (byte >= 'A' && byte <= 'F') {
            digit = (unsigned int)(byte - 'A') + 10u;
        } else {
            return -1;
        }
        value = (value << 4) | digit;
    }

    *out = value;
    return 0;
}

static int janus_json_append_utf8(char *output, size_t capacity, size_t *length,
                                  unsigned int codepoint) {
    if (codepoint == 0 || codepoint > 0x10ffffu) {
        return -1;
    }
    if (codepoint >= 0xd800u && codepoint <= 0xdfffu) {
        return -1;
    }

    if (codepoint < 0x80u) {
        if (*length + 1u > capacity) {
            return -1;
        }
        output[(*length)++] = (char)codepoint;
    } else if (codepoint < 0x800u) {
        if (*length + 2u > capacity) {
            return -1;
        }
        output[(*length)++] = (char)(0xc0u | (codepoint >> 6));
        output[(*length)++] = (char)(0x80u | (codepoint & 0x3fu));
    } else if (codepoint < 0x10000u) {
        if (*length + 3u > capacity) {
            return -1;
        }
        output[(*length)++] = (char)(0xe0u | (codepoint >> 12));
        output[(*length)++] = (char)(0x80u | ((codepoint >> 6) & 0x3fu));
        output[(*length)++] = (char)(0x80u | (codepoint & 0x3fu));
    } else {
        if (*length + 4u > capacity) {
            return -1;
        }
        output[(*length)++] = (char)(0xf0u | (codepoint >> 18));
        output[(*length)++] = (char)(0x80u | ((codepoint >> 12) & 0x3fu));
        output[(*length)++] = (char)(0x80u | ((codepoint >> 6) & 0x3fu));
        output[(*length)++] = (char)(0x80u | (codepoint & 0x3fu));
    }
    return 0;
}

static int janus_json_parse_string(janus_json_parser_t *parser, const char **out_data,
                                   size_t *out_length) {
    size_t scan;
    size_t end;
    size_t encoded_length;
    size_t output_length = 0;
    char *output;
    size_t index;

    if (parser->position >= parser->length || parser->data[parser->position] != '"') {
        janus_json_error(parser, -EINVAL, "expected string");
        return -1;
    }

    scan = parser->position + 1u;
    end = SIZE_MAX;
    while (scan < parser->length) {
        unsigned char byte = (unsigned char)parser->data[scan];

        if (byte == '"') {
            end = scan;
            break;
        }
        if (byte < 0x20u) {
            parser->position = scan;
            janus_json_error(parser, -EINVAL, "unescaped control byte in string");
            return -1;
        }
        if (byte == '\\') {
            scan++;
            if (scan >= parser->length) {
                break;
            }
            byte = (unsigned char)parser->data[scan];
            if (byte == 'u') {
                if (scan + 4u >= parser->length) {
                    parser->position = scan;
                    janus_json_error(parser, -EINVAL, "truncated unicode escape");
                    return -1;
                }
                scan += 4u;
            } else if (byte != '"' && byte != '\\' && byte != '/' && byte != 'b' && byte != 'f' &&
                       byte != 'n' && byte != 'r' && byte != 't') {
                parser->position = scan;
                janus_json_error(parser, -EINVAL, "invalid string escape");
                return -1;
            }
        }
        scan++;
    }

    if (end == SIZE_MAX) {
        parser->position = parser->length;
        janus_json_error(parser, -EINVAL, "unterminated string");
        return -1;
    }

    encoded_length = end - parser->position - 1u;
    output = (char *)janus_json_alloc(parser, encoded_length + 1u);
    if (output == NULL) {
        return -1;
    }

    index = parser->position + 1u;
    while (index < end) {
        unsigned char byte = (unsigned char)parser->data[index];

        if (byte != '\\') {
            output[output_length++] = (char)byte;
            index++;
        } else {
            unsigned char escape = (unsigned char)parser->data[index + 1u];

            index += 2u;
            switch (escape) {
                case '"':
                    output[output_length++] = '"';
                    break;
                case '\\':
                    output[output_length++] = '\\';
                    break;
                case '/':
                    output[output_length++] = '/';
                    break;
                case 'b':
                    output[output_length++] = '\b';
                    break;
                case 'f':
                    output[output_length++] = '\f';
                    break;
                case 'n':
                    output[output_length++] = '\n';
                    break;
                case 'r':
                    output[output_length++] = '\r';
                    break;
                case 't':
                    output[output_length++] = '\t';
                    break;
                case 'u': {
                    unsigned int codepoint;

                    if (janus_json_decode_hex4(parser->data + index, &codepoint) != 0) {
                        janus_json_error(parser, -EINVAL, "invalid unicode escape");
                        return -1;
                    }
                    index += 4u;

                    if (codepoint >= 0xd800u && codepoint <= 0xdbffu) {
                        unsigned int low;

                        if (index + 1u >= end || parser->data[index] != '\\' ||
                            parser->data[index + 1u] != 'u') {
                            janus_json_error(parser, -EINVAL, "missing low surrogate");
                            return -1;
                        }
                        index += 2u;
                        if (index + 4u > end ||
                            janus_json_decode_hex4(parser->data + index, &low) != 0 ||
                            low < 0xdc00u || low > 0xdfffu) {
                            janus_json_error(parser, -EINVAL, "invalid low surrogate");
                            return -1;
                        }
                        index += 4u;
                        codepoint = 0x10000u + ((codepoint - 0xd800u) << 10) + (low - 0xdc00u);
                    }

                    if (output_length > encoded_length ||
                        janus_json_append_utf8(output, encoded_length, &output_length, codepoint) !=
                            0) {
                        janus_json_error(parser, -EINVAL, "invalid unicode code point");
                        return -1;
                    }
                    break;
                }
                default:
                    janus_json_error(parser, -EINVAL, "invalid string escape");
                    return -1;
            }
        }

        if (parser->limits.max_string != SIZE_MAX && output_length > parser->limits.max_string) {
            janus_json_error(parser, -E2BIG, "string exceeds limit");
            return -1;
        }
    }

    output[output_length] = '\0';
    parser->position = end + 1u;
    *out_data = output;
    *out_length = output_length;
    return 0;
}

static int janus_json_parse_number(janus_json_parser_t *parser, janus_json_value_t *value) {
    size_t start = parser->position;
    size_t token_length;
    char token[JANUS_JSON_MAX_NUMBER_LEN + 1u];
    bool is_float = false;

    if (parser->position < parser->length && parser->data[parser->position] == '-') {
        parser->position++;
    }
    if (parser->position >= parser->length) {
        janus_json_error(parser, -EINVAL, "truncated number");
        return -1;
    }

    if (parser->data[parser->position] == '0') {
        parser->position++;
        if (parser->position < parser->length && parser->data[parser->position] >= '0' &&
            parser->data[parser->position] <= '9') {
            janus_json_error(parser, -EINVAL, "leading zero in number");
            return -1;
        }
    } else if (parser->data[parser->position] >= '1' && parser->data[parser->position] <= '9') {
        while (parser->position < parser->length && parser->data[parser->position] >= '0' &&
               parser->data[parser->position] <= '9') {
            parser->position++;
        }
    } else {
        janus_json_error(parser, -EINVAL, "invalid number");
        return -1;
    }

    if (parser->position < parser->length && parser->data[parser->position] == '.') {
        is_float = true;
        parser->position++;
        if (parser->position >= parser->length || parser->data[parser->position] < '0' ||
            parser->data[parser->position] > '9') {
            janus_json_error(parser, -EINVAL, "invalid fraction");
            return -1;
        }
        while (parser->position < parser->length && parser->data[parser->position] >= '0' &&
               parser->data[parser->position] <= '9') {
            parser->position++;
        }
    }

    if (parser->position < parser->length &&
        (parser->data[parser->position] == 'e' || parser->data[parser->position] == 'E')) {
        is_float = true;
        parser->position++;
        if (parser->position < parser->length &&
            (parser->data[parser->position] == '+' || parser->data[parser->position] == '-')) {
            parser->position++;
        }
        if (parser->position >= parser->length || parser->data[parser->position] < '0' ||
            parser->data[parser->position] > '9') {
            janus_json_error(parser, -EINVAL, "invalid exponent");
            return -1;
        }
        while (parser->position < parser->length && parser->data[parser->position] >= '0' &&
               parser->data[parser->position] <= '9') {
            parser->position++;
        }
    }

    token_length = parser->position - start;
    if (token_length == 0 || token_length > JANUS_JSON_MAX_NUMBER_LEN) {
        janus_json_error(parser, -E2BIG, "number token too long");
        return -1;
    }
    memcpy(token, parser->data + start, token_length);
    token[token_length] = '\0';

    if (is_float) {
        char *end = NULL;
        double number;

        errno = 0;
        number = strtod(token, &end);
        if (end == NULL || *end != '\0' || errno == ERANGE || !isfinite(number)) {
            janus_json_error(parser, -EINVAL, "number out of range");
            return -1;
        }
        value->type = JANUS_JSON_NUMBER;
        value->as.number = number;
    } else {
        char *end = NULL;
        long long integer;

        errno = 0;
        integer = strtoll(token, &end, 10);
        if (end == NULL || *end != '\0' || errno == ERANGE) {
            janus_json_error(parser, -EINVAL, "integer out of range");
            return -1;
        }
        value->type = JANUS_JSON_INTEGER;
        value->as.integer = (int64_t)integer;
    }

    return 0;
}

static int janus_json_parse_value(janus_json_parser_t *parser, janus_json_value_t **out);

static int janus_json_parse_array(janus_json_parser_t *parser, janus_json_value_t *value) {
    janus_json_item_t *head = NULL;
    janus_json_item_t *tail = NULL;
    size_t count = 0;

    parser->position++;
    janus_json_skip_ws(parser);

    if (parser->position < parser->length && parser->data[parser->position] == ']') {
        parser->position++;
        value->as.array.items = NULL;
        value->as.array.count = 0;
        return 0;
    }

    for (;;) {
        janus_json_value_t *item_value = NULL;
        janus_json_item_t *item;

        if (janus_json_parse_value(parser, &item_value) != 0) {
            return -1;
        }

        item = (janus_json_item_t *)janus_json_alloc(parser, sizeof(*item));
        if (item == NULL) {
            return -1;
        }
        item->value = item_value;
        item->next = NULL;
        if (tail == NULL) {
            head = item;
        } else {
            tail->next = item;
        }
        tail = item;
        count++;

        janus_json_skip_ws(parser);
        if (parser->position >= parser->length) {
            janus_json_error(parser, -EINVAL, "unterminated array");
            return -1;
        }
        if (parser->data[parser->position] == ',') {
            parser->position++;
            janus_json_skip_ws(parser);
            if (parser->position >= parser->length || parser->data[parser->position] == ']') {
                janus_json_error(parser, -EINVAL, "trailing comma in array");
                return -1;
            }
            continue;
        }
        if (parser->data[parser->position] == ']') {
            parser->position++;
            break;
        }
        janus_json_error(parser, -EINVAL, "expected ',' or ']'");
        return -1;
    }

    if (count > 0) {
        size_t index = 0;
        janus_json_item_t *item = head;

        value->as.array.items =
            (janus_json_value_t **)janus_json_alloc(parser, sizeof(*value->as.array.items) * count);
        if (value->as.array.items == NULL) {
            return -1;
        }
        while (item != NULL) {
            value->as.array.items[index++] = item->value;
            item = item->next;
        }
    }
    value->as.array.count = count;
    return 0;
}

static bool janus_json_object_has_key(const janus_json_value_t *value, const char *key,
                                      size_t key_len) {
    const janus_json_member_t *member;

    for (member = value->as.object.head; member != NULL; member = member->next) {
        if (member->key_len == key_len && memcmp(member->key, key, key_len) == 0) {
            return true;
        }
    }
    return false;
}

static int janus_json_parse_object(janus_json_parser_t *parser, janus_json_value_t *value) {
    parser->position++;
    janus_json_skip_ws(parser);

    if (parser->position < parser->length && parser->data[parser->position] == '}') {
        parser->position++;
        value->as.object.head = NULL;
        value->as.object.count = 0;
        return 0;
    }

    for (;;) {
        const char *key;
        size_t key_len;
        janus_json_value_t *member_value = NULL;
        janus_json_member_t *member;

        if (janus_json_parse_string(parser, &key, &key_len) != 0) {
            return -1;
        }

        janus_json_skip_ws(parser);
        if (parser->position >= parser->length || parser->data[parser->position] != ':') {
            janus_json_error(parser, -EINVAL, "expected ':'");
            return -1;
        }
        parser->position++;
        janus_json_skip_ws(parser);

        if (janus_json_parse_value(parser, &member_value) != 0) {
            return -1;
        }

        if (parser->limits.reject_duplicate_keys &&
            janus_json_object_has_key(value, key, key_len)) {
            janus_json_error(parser, -EINVAL, "duplicate object key");
            return -1;
        }

        member = (janus_json_member_t *)janus_json_alloc(parser, sizeof(*member));
        if (member == NULL) {
            return -1;
        }
        member->key = key;
        member->key_len = key_len;
        member->value = member_value;
        member->next = value->as.object.head;
        value->as.object.head = member;
        value->as.object.count++;

        janus_json_skip_ws(parser);
        if (parser->position >= parser->length) {
            janus_json_error(parser, -EINVAL, "unterminated object");
            return -1;
        }
        if (parser->data[parser->position] == ',') {
            parser->position++;
            janus_json_skip_ws(parser);
            if (parser->position >= parser->length || parser->data[parser->position] == '}') {
                janus_json_error(parser, -EINVAL, "trailing comma in object");
                return -1;
            }
            continue;
        }
        if (parser->data[parser->position] == '}') {
            parser->position++;
            break;
        }
        janus_json_error(parser, -EINVAL, "expected ',' or '}'");
        return -1;
    }

    return 0;
}

static int janus_json_parse_value(janus_json_parser_t *parser, janus_json_value_t **out) {
    janus_json_value_t *value;
    char byte;

    janus_json_skip_ws(parser);
    if (parser->position >= parser->length) {
        janus_json_error(parser, -EINVAL, "unexpected end of document");
        return -1;
    }

    byte = parser->data[parser->position];

    if (byte == '{' || byte == '[') {
        if (parser->depth >= parser->limits.max_depth) {
            janus_json_error(parser, -E2BIG, "document nesting too deep");
            return -1;
        }
        value = janus_json_new_value(parser, byte == '{' ? JANUS_JSON_OBJECT : JANUS_JSON_ARRAY);
        if (value == NULL) {
            return -1;
        }
        parser->depth++;
        if (byte == '{') {
            if (janus_json_parse_object(parser, value) != 0) {
                return -1;
            }
        } else {
            if (janus_json_parse_array(parser, value) != 0) {
                return -1;
            }
        }
        parser->depth--;
    } else if (byte == '"') {
        const char *string;
        size_t string_len;

        value = janus_json_new_value(parser, JANUS_JSON_STRING);
        if (value == NULL) {
            return -1;
        }
        if (janus_json_parse_string(parser, &string, &string_len) != 0) {
            return -1;
        }
        value->as.string.data = string;
        value->as.string.length = string_len;
    } else if (byte == 't') {
        if (parser->length - parser->position < 4u ||
            memcmp(parser->data + parser->position, "true", 4) != 0) {
            janus_json_error(parser, -EINVAL, "invalid literal");
            return -1;
        }
        value = janus_json_new_value(parser, JANUS_JSON_BOOL);
        if (value == NULL) {
            return -1;
        }
        value->as.boolean = true;
        parser->position += 4u;
    } else if (byte == 'f') {
        if (parser->length - parser->position < 5u ||
            memcmp(parser->data + parser->position, "false", 5) != 0) {
            janus_json_error(parser, -EINVAL, "invalid literal");
            return -1;
        }
        value = janus_json_new_value(parser, JANUS_JSON_BOOL);
        if (value == NULL) {
            return -1;
        }
        value->as.boolean = false;
        parser->position += 5u;
    } else if (byte == 'n') {
        if (parser->length - parser->position < 4u ||
            memcmp(parser->data + parser->position, "null", 4) != 0) {
            janus_json_error(parser, -EINVAL, "invalid literal");
            return -1;
        }
        value = janus_json_new_value(parser, JANUS_JSON_NULL);
        if (value == NULL) {
            return -1;
        }
        parser->position += 4u;
    } else if (byte == '-' || (byte >= '0' && byte <= '9')) {
        value = janus_json_new_value(parser, JANUS_JSON_INTEGER);
        if (value == NULL) {
            return -1;
        }
        if (janus_json_parse_number(parser, value) != 0) {
            return -1;
        }
    } else {
        janus_json_error(parser, -EINVAL, "unexpected character");
        return -1;
    }

    *out = value;
    return 0;
}

int janus_json_parse(janus_pool_t *pool, const char *data, size_t length,
                     const janus_json_limits_t *limits, janus_json_value_t **out,
                     janus_error_t *error) {
    janus_json_limits_t defaults;
    janus_json_parser_t parser;
    janus_json_value_t *value = NULL;

    if (pool == NULL || data == NULL || out == NULL) {
        if (error != NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid JSON parse arguments");
        }
        return -EINVAL;
    }

    if (limits == NULL) {
        janus_json_limits_defaults(&defaults);
        limits = &defaults;
    }

    if (error != NULL) {
        janus_error_clear(error);
    }

    if (limits->max_bytes != SIZE_MAX && length > limits->max_bytes) {
        if (error != NULL) {
            JANUS_ERROR_SET(error, -E2BIG, "JSON document exceeds %zu bytes", limits->max_bytes);
        }
        return -E2BIG;
    }

    memset(&parser, 0, sizeof(parser));
    parser.pool = pool;
    parser.data = data;
    parser.length = length;
    parser.limits = *limits;
    parser.error = error;

    janus_json_skip_ws(&parser);
    if (parser.position >= parser.length) {
        janus_json_error(&parser, -EINVAL, "empty document");
        return -EINVAL;
    }

    if (janus_json_parse_value(&parser, &value) != 0) {
        return error != NULL ? error->code : -EINVAL;
    }

    janus_json_skip_ws(&parser);
    if (parser.position != parser.length) {
        janus_json_error(&parser, -EINVAL, "trailing data after document");
        return -EINVAL;
    }

    *out = value;
    return 0;
}

const janus_json_value_t *janus_json_object_get(const janus_json_value_t *object, const char *key,
                                                size_t key_len) {
    const janus_json_member_t *member;

    if (object == NULL || object->type != JANUS_JSON_OBJECT || key == NULL) {
        return NULL;
    }

    for (member = object->as.object.head; member != NULL; member = member->next) {
        if (member->key_len == key_len && memcmp(member->key, key, key_len) == 0) {
            return member->value;
        }
    }
    return NULL;
}

const janus_json_value_t *janus_json_object_get_cstr(const janus_json_value_t *object,
                                                     const char *key) {
    if (key == NULL) {
        return NULL;
    }
    return janus_json_object_get(object, key, strlen(key));
}

const janus_json_value_t *janus_json_array_get(const janus_json_value_t *array, size_t index) {
    if (array == NULL || array->type != JANUS_JSON_ARRAY || index >= array->as.array.count) {
        return NULL;
    }
    return array->as.array.items[index];
}

size_t janus_json_array_count(const janus_json_value_t *array) {
    return array != NULL && array->type == JANUS_JSON_ARRAY ? array->as.array.count : 0;
}

size_t janus_json_object_count(const janus_json_value_t *object) {
    return object != NULL && object->type == JANUS_JSON_OBJECT ? object->as.object.count : 0;
}

const janus_json_member_t *janus_json_object_first(const janus_json_value_t *object) {
    return object != NULL && object->type == JANUS_JSON_OBJECT ? object->as.object.head : NULL;
}

bool janus_json_get_bool(const janus_json_value_t *value, bool *out) {
    if (value == NULL || value->type != JANUS_JSON_BOOL || out == NULL) {
        return false;
    }
    *out = value->as.boolean;
    return true;
}

bool janus_json_get_int(const janus_json_value_t *value, int64_t *out) {
    if (value == NULL || value->type != JANUS_JSON_INTEGER || out == NULL) {
        return false;
    }
    *out = value->as.integer;
    return true;
}

bool janus_json_get_string(const janus_json_value_t *value, const char **out, size_t *out_len) {
    if (value == NULL || value->type != JANUS_JSON_STRING || out == NULL || out_len == NULL) {
        return false;
    }
    *out = value->as.string.data;
    *out_len = value->as.string.length;
    return true;
}

static int janus_json_write_indent(janus_buffer_t *output, size_t level) {
    size_t index;

    for (index = 0; index < level; index++) {
        int result = janus_buffer_append(output, "  ", 2);
        if (result != 0) {
            return result;
        }
    }
    return 0;
}

int janus_json_write_string(janus_buffer_t *output, const char *data, size_t length) {
    size_t index;
    int result;

    if (output == NULL || (data == NULL && length > 0)) {
        return -EINVAL;
    }

    result = janus_buffer_append(output, "\"", 1);
    if (result != 0) {
        return result;
    }

    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)data[index];

        if (byte == '"' || byte == '\\') {
            char escaped[2] = {'\\', (char)byte};
            result = janus_buffer_append(output, escaped, 2);
        } else if (byte == '\b') {
            result = janus_buffer_append(output, "\\b", 2);
        } else if (byte == '\f') {
            result = janus_buffer_append(output, "\\f", 2);
        } else if (byte == '\n') {
            result = janus_buffer_append(output, "\\n", 2);
        } else if (byte == '\r') {
            result = janus_buffer_append(output, "\\r", 2);
        } else if (byte == '\t') {
            result = janus_buffer_append(output, "\\t", 2);
        } else if (byte < 0x20u) {
            char escaped[7];
            (void)snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned int)byte);
            result = janus_buffer_append(output, escaped, 6);
        } else {
            result = janus_buffer_append(output, &data[index], 1);
        }

        if (result != 0) {
            return result;
        }
    }

    return janus_buffer_append(output, "\"", 1);
}

static int janus_json_write_value(const janus_json_value_t *value, janus_buffer_t *output,
                                  bool pretty, size_t level) {
    int result;

    if (value == NULL) {
        return janus_buffer_append(output, "null", 4);
    }

    switch (value->type) {
        case JANUS_JSON_NULL:
            return janus_buffer_append(output, "null", 4);
        case JANUS_JSON_BOOL:
            return janus_buffer_append(output, value->as.boolean ? "true" : "false",
                                       value->as.boolean ? 4 : 5);
        case JANUS_JSON_INTEGER: {
            char buffer[32];
            int written = snprintf(buffer, sizeof(buffer), "%lld", (long long)value->as.integer);
            if (written < 0 || (size_t)written >= sizeof(buffer)) {
                return -EOVERFLOW;
            }
            return janus_buffer_append(output, buffer, (size_t)written);
        }
        case JANUS_JSON_NUMBER: {
            char buffer[40];
            int written;

            if (!isfinite(value->as.number)) {
                return -EINVAL;
            }
            written = snprintf(buffer, sizeof(buffer), "%.17g", value->as.number);
            if (written < 0 || (size_t)written >= sizeof(buffer)) {
                return -EOVERFLOW;
            }
            return janus_buffer_append(output, buffer, (size_t)written);
        }
        case JANUS_JSON_STRING:
            return janus_json_write_string(output, value->as.string.data, value->as.string.length);
        case JANUS_JSON_ARRAY:
            result = janus_buffer_append(output, "[", 1);
            if (result != 0) {
                return result;
            }
            if (value->as.array.count > 0) {
                size_t index;

                if (pretty) {
                    result = janus_buffer_append(output, "\n", 1);
                    if (result != 0) {
                        return result;
                    }
                }
                for (index = 0; index < value->as.array.count; index++) {
                    if (pretty) {
                        result = janus_json_write_indent(output, level + 1u);
                        if (result != 0) {
                            return result;
                        }
                    }
                    result = janus_json_write_value(value->as.array.items[index], output, pretty,
                                                    level + 1u);
                    if (result != 0) {
                        return result;
                    }
                    if (index + 1u < value->as.array.count) {
                        result = janus_buffer_append(output, ",", 1);
                        if (result != 0) {
                            return result;
                        }
                    }
                    if (pretty) {
                        result = janus_buffer_append(output, "\n", 1);
                        if (result != 0) {
                            return result;
                        }
                    }
                }
                if (pretty) {
                    result = janus_json_write_indent(output, level);
                    if (result != 0) {
                        return result;
                    }
                }
            }
            return janus_buffer_append(output, "]", 1);
        case JANUS_JSON_OBJECT: {
            const janus_json_member_t *member;
            size_t index = 0;

            result = janus_buffer_append(output, "{", 1);
            if (result != 0) {
                return result;
            }
            if (value->as.object.count > 0) {
                if (pretty) {
                    result = janus_buffer_append(output, "\n", 1);
                    if (result != 0) {
                        return result;
                    }
                }
                for (member = value->as.object.head; member != NULL; member = member->next) {
                    if (pretty) {
                        result = janus_json_write_indent(output, level + 1u);
                        if (result != 0) {
                            return result;
                        }
                    }
                    result = janus_json_write_string(output, member->key, member->key_len);
                    if (result != 0) {
                        return result;
                    }
                    result = janus_buffer_append(output, pretty ? ": " : ":", pretty ? 2 : 1);
                    if (result != 0) {
                        return result;
                    }
                    result = janus_json_write_value(member->value, output, pretty, level + 1u);
                    if (result != 0) {
                        return result;
                    }
                    index++;
                    if (index < value->as.object.count) {
                        result = janus_buffer_append(output, ",", 1);
                        if (result != 0) {
                            return result;
                        }
                    }
                    if (pretty) {
                        result = janus_buffer_append(output, "\n", 1);
                        if (result != 0) {
                            return result;
                        }
                    }
                }
                if (pretty) {
                    result = janus_json_write_indent(output, level);
                    if (result != 0) {
                        return result;
                    }
                }
            }
            return janus_buffer_append(output, "}", 1);
        }
        default:
            return -EINVAL;
    }
}

int janus_json_write(const janus_json_value_t *value, janus_buffer_t *output, bool pretty) {
    if (output == NULL) {
        return -EINVAL;
    }
    return janus_json_write_value(value, output, pretty, 0);
}
