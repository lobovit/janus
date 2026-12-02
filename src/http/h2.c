#include "janus/http/h2.h"

#include <errno.h>
#include <string.h>

typedef struct janus_h2_static_entry {
    const char *name;
    const char *value;
} janus_h2_static_entry_t;

static const janus_h2_static_entry_t janus_h2_static_table[] = {
    {NULL, NULL},
    {":authority", ""},
    {":method", "GET"},
    {":method", "POST"},
    {":path", "/"},
    {":path", "/index.html"},
    {":scheme", "http"},
    {":scheme", "https"},
    {":status", "200"},
    {":status", "204"},
    {":status", "206"},
    {":status", "304"},
    {":status", "400"},
    {":status", "404"},
    {":status", "500"},
    {"accept-charset", ""},
    {"accept-encoding", "gzip, deflate"},
    {"accept-language", ""},
    {"accept-ranges", ""},
    {"accept", ""},
    {"access-control-allow-origin", ""},
    {"age", ""},
    {"allow", ""},
    {"authorization", ""},
    {"cache-control", ""},
    {"content-disposition", ""},
    {"content-encoding", ""},
    {"content-language", ""},
    {"content-length", ""},
    {"content-location", ""},
    {"content-range", ""},
    {"content-type", ""},
    {"cookie", ""},
    {"date", ""},
    {"etag", ""},
    {"expect", ""},
    {"expires", ""},
    {"from", ""},
    {"host", ""},
    {"if-match", ""},
    {"if-modified-since", ""},
    {"if-none-match", ""},
    {"if-range", ""},
    {"if-unmodified-since", ""},
    {"last-modified", ""},
    {"link", ""},
    {"location", ""},
    {"max-forwards", ""},
    {"proxy-authenticate", ""},
    {"proxy-authorization", ""},
    {"range", ""},
    {"referer", ""},
    {"refresh", ""},
    {"retry-after", ""},
    {"server", ""},
    {"set-cookie", ""},
    {"strict-transport-security", ""},
    {"transfer-encoding", ""},
    {"user-agent", ""},
    {"vary", ""},
    {"via", ""},
    {"www-authenticate", ""},
};

enum {
    JANUS_H2_STATIC_COUNT = sizeof(janus_h2_static_table) / sizeof(janus_h2_static_table[0]) - 1u,
};

static const janus_h2_static_entry_t *janus_h2_static_entry(uint64_t index) {
    if (index == 0 || index > JANUS_H2_STATIC_COUNT) {
        return NULL;
    }
    return &janus_h2_static_table[index];
}

bool janus_h2_preface_matches(const unsigned char *data, size_t length) {
    return data != NULL && length >= JANUS_H2_PREFACE_LEN &&
           memcmp(data, JANUS_H2_PREFACE, JANUS_H2_PREFACE_LEN) == 0;
}

int janus_h2_frame_header_parse(const unsigned char *data, size_t length, uint32_t max_frame_size,
                                janus_h2_frame_header_t *out) {
    if (data == NULL || out == NULL || length < 9u) {
        return -EINVAL;
    }

    out->length = ((uint32_t)data[0] << 16) | ((uint32_t)data[1] << 8) | (uint32_t)data[2];
    out->type = data[3];
    out->flags = data[4];
    out->stream_id = (((uint32_t)data[5] & 0x7fu) << 24) | ((uint32_t)data[6] << 16) |
                     ((uint32_t)data[7] << 8) | (uint32_t)data[8];
    if (out->length > max_frame_size) {
        return -E2BIG;
    }
    return 0;
}

int janus_h2_frame_header_encode(const janus_h2_frame_header_t *header, unsigned char out[9]) {
    if (header == NULL || out == NULL || header->length > 0xffffffu ||
        header->stream_id > 0x7fffffffu) {
        return -EINVAL;
    }

    out[0] = (unsigned char)(header->length >> 16);
    out[1] = (unsigned char)(header->length >> 8);
    out[2] = (unsigned char)header->length;
    out[3] = header->type;
    out[4] = header->flags;
    out[5] = (unsigned char)((header->stream_id >> 24) & 0x7fu);
    out[6] = (unsigned char)(header->stream_id >> 16);
    out[7] = (unsigned char)(header->stream_id >> 8);
    out[8] = (unsigned char)header->stream_id;
    return 0;
}

static int janus_h2_hpack_decode_int(const unsigned char *data, size_t length, size_t *position,
                                     unsigned prefix_bits, uint64_t *out) {
    uint8_t first;
    uint64_t mask;
    uint64_t value;
    unsigned shift = 0;

    if (data == NULL || position == NULL || out == NULL || *position >= length ||
        prefix_bits == 0 || prefix_bits > 8) {
        return -EINVAL;
    }
    mask = (1u << prefix_bits) - 1u;
    first = data[(*position)++];
    value = first & mask;
    if (value < mask) {
        *out = value;
        return 0;
    }

    for (;;) {
        uint8_t byte;

        if (*position >= length) {
            return -EINVAL;
        }
        byte = data[(*position)++];
        if (shift >= 63u || (uint64_t)(byte & 0x7fu) > ((UINT64_MAX - value) >> shift)) {
            return -E2BIG;
        }
        value += (uint64_t)(byte & 0x7fu) << shift;
        if ((byte & 0x80u) == 0) {
            break;
        }
        shift += 7u;
    }
    *out = value;
    return 0;
}

static int janus_h2_hpack_decode_string(const unsigned char *data, size_t length, size_t *position,
                                        const char **out, size_t *out_len) {
    bool huffman;
    uint64_t string_len;
    int result;

    if (data == NULL || position == NULL || out == NULL || out_len == NULL || *position >= length) {
        return -EINVAL;
    }
    huffman = (data[*position] & 0x80u) != 0;
    result = janus_h2_hpack_decode_int(data, length, position, 7, &string_len);
    if (result != 0) {
        return result;
    }
    if (huffman) {
        return -ENOTSUP;
    }
    if (string_len > length - *position) {
        return -EINVAL;
    }
    *out = (const char *)data + *position;
    *out_len = (size_t)string_len;
    *position += (size_t)string_len;
    return 0;
}

static int janus_h2_hpack_append(janus_h2_header_field_t *fields, size_t capacity, size_t *count,
                                 size_t *total, size_t max_header_list, const char *name,
                                 size_t name_len, const char *value, size_t value_len) {
    size_t entry_size = name_len + value_len + 32u;

    if (*count >= capacity || *total > max_header_list || entry_size > max_header_list - *total) {
        return -E2BIG;
    }
    fields[*count].name = name;
    fields[*count].name_len = name_len;
    fields[*count].value = value;
    fields[*count].value_len = value_len;
    *count += 1u;
    *total += entry_size;
    return 0;
}

int janus_h2_hpack_decode(const unsigned char *data, size_t length, janus_h2_header_field_t *fields,
                          size_t capacity, size_t *count, size_t *consumed,
                          size_t max_header_list) {
    size_t position = 0;
    size_t total = 0;
    int result = 0;

    if (data == NULL || fields == NULL || count == NULL || consumed == NULL ||
        max_header_list == 0) {
        return -EINVAL;
    }
    *count = 0;

    while (position < length) {
        uint8_t first = data[position];
        uint64_t index;
        const janus_h2_static_entry_t *entry;
        const char *name;
        size_t name_len;
        const char *value;
        size_t value_len;

        if ((first & 0x80u) != 0) {
            result = janus_h2_hpack_decode_int(data, length, &position, 7, &index);
            if (result != 0) {
                break;
            }
            entry = janus_h2_static_entry(index);
            if (entry == NULL) {
                result = -ENOTSUP;
                break;
            }
            name = entry->name;
            name_len = strlen(entry->name);
            value = entry->value;
            value_len = strlen(entry->value);
        } else if ((first & 0xc0u) == 0x40u || (first & 0xf0u) == 0x00u ||
                   (first & 0xf0u) == 0x10u) {
            unsigned prefix_bits = (first & 0xc0u) == 0x40u ? 6u : 4u;

            result = janus_h2_hpack_decode_int(data, length, &position, prefix_bits, &index);
            if (result != 0) {
                break;
            }
            if (index == 0) {
                result = janus_h2_hpack_decode_string(data, length, &position, &name, &name_len);
                if (result != 0) {
                    break;
                }
            } else {
                entry = janus_h2_static_entry(index);
                if (entry == NULL) {
                    result = -ENOTSUP;
                    break;
                }
                name = entry->name;
                name_len = strlen(entry->name);
            }
            result = janus_h2_hpack_decode_string(data, length, &position, &value, &value_len);
            if (result != 0) {
                break;
            }
        } else {
            result = -ENOTSUP;
            break;
        }

        result = janus_h2_hpack_append(fields, capacity, count, &total, max_header_list, name,
                                       name_len, value, value_len);
        if (result != 0) {
            break;
        }
    }

    *consumed = position;
    return result;
}

static int janus_h2_hpack_encode_int(janus_buffer_t *output, uint8_t first_bits,
                                     unsigned prefix_bits, uint64_t value) {
    uint8_t mask = (uint8_t)((1u << prefix_bits) - 1u);
    int result;

    if (value < mask) {
        return janus_buffer_append_byte(output, (unsigned char)(first_bits | (uint8_t)value));
    }
    result = janus_buffer_append_byte(output, (unsigned char)(first_bits | mask));
    if (result != 0) {
        return result;
    }
    value -= mask;
    while (value >= 128u) {
        result = janus_buffer_append_byte(output, (unsigned char)((value & 0x7fu) | 0x80u));
        if (result != 0) {
            return result;
        }
        value >>= 7u;
    }
    return janus_buffer_append_byte(output, (unsigned char)value);
}

static int janus_h2_hpack_encode_string(janus_buffer_t *output, const char *data, size_t length) {
    int result = janus_h2_hpack_encode_int(output, 0, 7, length);

    if (result != 0) {
        return result;
    }
    return janus_buffer_append(output, data, length);
}

static uint64_t janus_h2_hpack_find_exact(const char *name, size_t name_len, const char *value,
                                          size_t value_len) {
    uint64_t index;

    for (index = 1; index <= JANUS_H2_STATIC_COUNT; index++) {
        const janus_h2_static_entry_t *entry = &janus_h2_static_table[index];

        if (strlen(entry->name) == name_len && memcmp(entry->name, name, name_len) == 0 &&
            strlen(entry->value) == value_len && memcmp(entry->value, value, value_len) == 0) {
            return index;
        }
    }
    return 0;
}

static uint64_t janus_h2_hpack_find_name(const char *name, size_t name_len) {
    uint64_t index;

    for (index = 1; index <= JANUS_H2_STATIC_COUNT; index++) {
        const janus_h2_static_entry_t *entry = &janus_h2_static_table[index];

        if (strlen(entry->name) == name_len && memcmp(entry->name, name, name_len) == 0) {
            return index;
        }
    }
    return 0;
}

int janus_h2_hpack_encode(const janus_h2_header_field_t *fields, size_t count,
                          janus_buffer_t *output) {
    size_t index;
    int result;

    if (fields == NULL || output == NULL) {
        return -EINVAL;
    }

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &fields[index];
        uint64_t static_index =
            janus_h2_hpack_find_exact(field->name, field->name_len, field->value, field->value_len);

        if (static_index != 0) {
            result = janus_h2_hpack_encode_int(output, 0x80u, 7, static_index);
        } else {
            static_index = janus_h2_hpack_find_name(field->name, field->name_len);
            result = janus_h2_hpack_encode_int(output, 0x00u, 4, static_index);
            if (result == 0 && static_index == 0) {
                result = janus_h2_hpack_encode_string(output, field->name, field->name_len);
            }
            if (result == 0) {
                result = janus_h2_hpack_encode_string(output, field->value, field->value_len);
            }
        }
        if (result != 0) {
            return result;
        }
    }
    return 0;
}
