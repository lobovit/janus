#include "janus/http/h2.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "h2_huffman_table.h"

#include "janus/http/headers.h"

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

enum {
    JANUS_H2_HUFFMAN_SCRATCH = 65536,
};

typedef struct janus_h2_hpack_dynamic_entry {
    char *name;
    size_t name_len;
    char *value;
    size_t value_len;
} janus_h2_hpack_dynamic_entry_t;

struct janus_h2_hpack_context {
    size_t max_allowed_size;
    size_t max_size;
    size_t size;
    size_t count;
    size_t capacity;
    janus_h2_hpack_dynamic_entry_t *entries;
};

static _Thread_local unsigned char janus_h2_huffman_scratch[JANUS_H2_HUFFMAN_SCRATCH];
static _Thread_local size_t janus_h2_huffman_used;
static _Thread_local unsigned char janus_h2_field_scratch[JANUS_H2_HUFFMAN_SCRATCH];
static _Thread_local size_t janus_h2_field_used;

static void janus_h2_hpack_dynamic_clear(janus_h2_hpack_context_t *context) {
    size_t index;

    for (index = 0; index < context->count; index++) {
        free(context->entries[index].name);
        free(context->entries[index].value);
    }
    context->count = 0;
    context->size = 0;
}

static void janus_h2_hpack_dynamic_evict_one(janus_h2_hpack_context_t *context) {
    if (context->count == 0) {
        return;
    }
    free(context->entries[context->count - 1u].name);
    free(context->entries[context->count - 1u].value);
    context->size -= context->entries[context->count - 1u].name_len +
                     context->entries[context->count - 1u].value_len + 32u;
    context->count--;
}

static int janus_h2_hpack_dynamic_add(janus_h2_hpack_context_t *context, const char *name,
                                      size_t name_len, const char *value, size_t value_len) {
    janus_h2_hpack_dynamic_entry_t entry;
    size_t entry_size;
    size_t index;

    if (name_len > SIZE_MAX - value_len - 32u) {
        return -E2BIG;
    }
    entry_size = name_len + value_len + 32u;
    while (context->count > 0 && context->size + entry_size > context->max_size) {
        janus_h2_hpack_dynamic_evict_one(context);
    }
    if (entry_size > context->max_size) {
        return 0;
    }
    if (context->count >= context->capacity) {
        size_t next_capacity = context->capacity != 0 ? context->capacity * 2u : 16u;
        janus_h2_hpack_dynamic_entry_t *next = (janus_h2_hpack_dynamic_entry_t *)realloc(
            context->entries, next_capacity * sizeof(*next));

        if (next == NULL) {
            return -ENOMEM;
        }
        context->entries = next;
        context->capacity = next_capacity;
    }

    entry.name = (char *)malloc(name_len + 1u);
    entry.value = (char *)malloc(value_len + 1u);
    if (entry.name == NULL || entry.value == NULL) {
        free(entry.name);
        free(entry.value);
        return -ENOMEM;
    }
    memcpy(entry.name, name, name_len);
    entry.name[name_len] = '\0';
    memcpy(entry.value, value, value_len);
    entry.value[value_len] = '\0';
    entry.name_len = name_len;
    entry.value_len = value_len;

    for (index = context->count; index > 0; index--) {
        context->entries[index] = context->entries[index - 1u];
    }
    context->entries[0] = entry;
    context->count++;
    context->size += entry_size;
    return 0;
}

static const janus_h2_hpack_dynamic_entry_t *
janus_h2_hpack_dynamic_get(const janus_h2_hpack_context_t *context, uint64_t index) {
    if (index < 62u) {
        return NULL;
    }
    index -= 62u;
    if (index >= context->count) {
        return NULL;
    }
    return &context->entries[index];
}

static int janus_h2_hpack_dynamic_resize(janus_h2_hpack_context_t *context, size_t max_size) {
    if (max_size > context->max_allowed_size) {
        return -EINVAL;
    }
    context->max_size = max_size;
    while (context->count > 0 && context->size > context->max_size) {
        janus_h2_hpack_dynamic_evict_one(context);
    }
    return 0;
}

int janus_h2_hpack_context_init(janus_h2_hpack_context_t **out, size_t max_size) {
    janus_h2_hpack_context_t *context;

    if (out == NULL) {
        return -EINVAL;
    }
    *out = NULL;
    context = (janus_h2_hpack_context_t *)calloc(1, sizeof(*context));
    if (context == NULL) {
        return -ENOMEM;
    }
    context->max_allowed_size = max_size != 0 ? max_size : 4096u;
    context->max_size = context->max_allowed_size;
    *out = context;
    return 0;
}

void janus_h2_hpack_context_destroy(janus_h2_hpack_context_t *context) {
    if (context == NULL) {
        return;
    }
    janus_h2_hpack_dynamic_clear(context);
    free(context->entries);
    free(context);
}

static int janus_h2_huffman_decode(const unsigned char *data, size_t length, const char **out,
                                   size_t *out_len) {
    uint32_t code = 0;
    unsigned bits = 0;
    size_t input_index;
    size_t output_start = janus_h2_huffman_used;
    size_t output_index = output_start;

    for (input_index = 0; input_index < length; input_index++) {
        int bit;

        for (bit = 7; bit >= 0; bit--) {
            unsigned symbol;
            bool found = false;

            code = (code << 1u) | ((data[input_index] >> bit) & 1u);
            bits++;
            for (symbol = 0; symbol < 257u; symbol++) {
                if (janus_h2_huffman_lengths[symbol] == bits &&
                    janus_h2_huffman_codes[symbol] == code) {
                    if (symbol == 256u) {
                        return -EINVAL;
                    }
                    if (output_index >= JANUS_H2_HUFFMAN_SCRATCH) {
                        return -E2BIG;
                    }
                    janus_h2_huffman_scratch[output_index++] = (unsigned char)symbol;
                    code = 0;
                    bits = 0;
                    found = true;
                    break;
                }
            }
            if (!found && bits > 30u) {
                return -EINVAL;
            }
        }
    }
    if (bits > 7u || code != ((1u << bits) - 1u)) {
        return -EINVAL;
    }
    *out = (const char *)janus_h2_huffman_scratch + output_start;
    *out_len = output_index - output_start;
    janus_h2_huffman_used = output_index;
    return 0;
}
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

int janus_h2_preface_feed(size_t *offset, const unsigned char *data, size_t length,
                          bool *complete) {
    size_t index;

    if (offset == NULL || complete == NULL || (length != 0 && data == NULL) ||
        *offset > JANUS_H2_PREFACE_LEN) {
        return -EINVAL;
    }
    for (index = 0; index < length && *offset < JANUS_H2_PREFACE_LEN; index++) {
        if (data[index] != (unsigned char)JANUS_H2_PREFACE[*offset]) {
            return -EINVAL;
        }
        (*offset)++;
    }
    *complete = *offset == JANUS_H2_PREFACE_LEN;
    return 0;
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

enum {
    JANUS_H2_SETTINGS_HEADER_TABLE_SIZE = 0x1,
    JANUS_H2_SETTINGS_ENABLE_PUSH = 0x2,
    JANUS_H2_SETTINGS_MAX_CONCURRENT_STREAMS = 0x3,
    JANUS_H2_SETTINGS_INITIAL_WINDOW_SIZE = 0x4,
    JANUS_H2_SETTINGS_MAX_FRAME_SIZE = 0x5,
    JANUS_H2_SETTINGS_MAX_HEADER_LIST_SIZE = 0x6,
    JANUS_H2_SETTINGS_ENTRY_SIZE = 6,
    JANUS_H2_DEFAULT_MAX_FRAME_SIZE = 16384,
    JANUS_H2_MAX_WINDOW = 0x7fffffffu,
};

void janus_h2_settings_defaults(janus_h2_settings_t *settings) {
    if (settings == NULL) {
        return;
    }
    memset(settings, 0, sizeof(*settings));
    settings->header_table_size = 4096;
    settings->max_concurrent_streams = UINT32_MAX;
    settings->initial_window_size = 65535;
    settings->max_frame_size = JANUS_H2_DEFAULT_MAX_FRAME_SIZE;
    settings->max_header_list_size = 65536;
    settings->enable_push = false;
}

int janus_h2_settings_parse(const unsigned char *payload, size_t length,
                            janus_h2_settings_t *settings) {
    size_t position;

    if (settings == NULL || (length != 0 && payload == NULL) ||
        length % JANUS_H2_SETTINGS_ENTRY_SIZE != 0) {
        return -EINVAL;
    }
    janus_h2_settings_defaults(settings);

    for (position = 0; position < length; position += JANUS_H2_SETTINGS_ENTRY_SIZE) {
        uint16_t identifier =
            (uint16_t)(((uint16_t)payload[position] << 8) | (uint16_t)payload[position + 1u]);
        uint32_t value = ((uint32_t)payload[position + 2u] << 24) |
                         ((uint32_t)payload[position + 3u] << 16) |
                         ((uint32_t)payload[position + 4u] << 8) | (uint32_t)payload[position + 5u];

        switch (identifier) {
            case JANUS_H2_SETTINGS_HEADER_TABLE_SIZE:
                settings->header_table_size = value;
                settings->has_header_table_size = true;
                break;
            case JANUS_H2_SETTINGS_ENABLE_PUSH:
                if (value > 1u) {
                    return -EINVAL;
                }
                settings->enable_push = value != 0;
                settings->has_enable_push = true;
                break;
            case JANUS_H2_SETTINGS_MAX_CONCURRENT_STREAMS:
                settings->max_concurrent_streams = value;
                settings->has_max_concurrent_streams = true;
                break;
            case JANUS_H2_SETTINGS_INITIAL_WINDOW_SIZE:
                if (value > JANUS_H2_MAX_WINDOW) {
                    return -EINVAL;
                }
                settings->initial_window_size = value;
                settings->has_initial_window_size = true;
                break;
            case JANUS_H2_SETTINGS_MAX_FRAME_SIZE:
                if (value < JANUS_H2_DEFAULT_MAX_FRAME_SIZE || value > 0xffffffu) {
                    return -EINVAL;
                }
                settings->max_frame_size = value;
                settings->has_max_frame_size = true;
                break;
            case JANUS_H2_SETTINGS_MAX_HEADER_LIST_SIZE:
                settings->max_header_list_size = value;
                settings->has_max_header_list_size = true;
                break;
            default:
                break;
        }
    }
    return 0;
}

static int janus_h2_settings_append(janus_buffer_t *output, uint16_t identifier, uint32_t value) {
    unsigned char entry[JANUS_H2_SETTINGS_ENTRY_SIZE];

    entry[0] = (unsigned char)(identifier >> 8);
    entry[1] = (unsigned char)identifier;
    entry[2] = (unsigned char)(value >> 24);
    entry[3] = (unsigned char)(value >> 16);
    entry[4] = (unsigned char)(value >> 8);
    entry[5] = (unsigned char)value;
    return janus_buffer_append(output, entry, sizeof(entry));
}

int janus_h2_settings_encode(const janus_h2_settings_t *settings, janus_buffer_t *output) {
    int result;

    if (settings == NULL || output == NULL) {
        return -EINVAL;
    }
    if (settings->has_initial_window_size && settings->initial_window_size > JANUS_H2_MAX_WINDOW) {
        return -EINVAL;
    }
    if (settings->has_max_frame_size &&
        (settings->max_frame_size < JANUS_H2_DEFAULT_MAX_FRAME_SIZE ||
         settings->max_frame_size > 0xffffffu)) {
        return -EINVAL;
    }

#define JANUS_H2_SETTINGS_WRITE(flag, id, field)                                                   \
    do {                                                                                           \
        if (settings->flag) {                                                                      \
            result = janus_h2_settings_append(output, id, settings->field);                        \
            if (result != 0) {                                                                     \
                return result;                                                                     \
            }                                                                                      \
        }                                                                                          \
    } while (0)

    JANUS_H2_SETTINGS_WRITE(has_header_table_size, JANUS_H2_SETTINGS_HEADER_TABLE_SIZE,
                            header_table_size);
    JANUS_H2_SETTINGS_WRITE(has_enable_push, JANUS_H2_SETTINGS_ENABLE_PUSH, enable_push);
    JANUS_H2_SETTINGS_WRITE(has_max_concurrent_streams, JANUS_H2_SETTINGS_MAX_CONCURRENT_STREAMS,
                            max_concurrent_streams);
    JANUS_H2_SETTINGS_WRITE(has_initial_window_size, JANUS_H2_SETTINGS_INITIAL_WINDOW_SIZE,
                            initial_window_size);
    JANUS_H2_SETTINGS_WRITE(has_max_frame_size, JANUS_H2_SETTINGS_MAX_FRAME_SIZE, max_frame_size);
    JANUS_H2_SETTINGS_WRITE(has_max_header_list_size, JANUS_H2_SETTINGS_MAX_HEADER_LIST_SIZE,
                            max_header_list_size);
#undef JANUS_H2_SETTINGS_WRITE
    return 0;
}
static uint32_t janus_h2_read_u32(const unsigned char *data) {
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) |
           (uint32_t)data[3];
}

int janus_h2_frame_validate(const janus_h2_frame_header_t *header, const unsigned char *payload,
                            size_t length) {
    size_t padding = 0;
    size_t required;

    if (header == NULL || header->length != length || (length != 0 && payload == NULL)) {
        return -EINVAL;
    }
    if ((header->flags & JANUS_H2_FLAG_PADDED) != 0) {
        if (length < 1u || payload[0] >= length) {
            return -EINVAL;
        }
        padding = (size_t)payload[0] + 1u;
    }

    switch (header->type) {
        case JANUS_H2_FRAME_DATA:
            return header->stream_id != 0 ? 0 : -EINVAL;
        case JANUS_H2_FRAME_HEADERS:
            if (header->stream_id == 0) {
                return -EINVAL;
            }
            required = padding;
            if ((header->flags & JANUS_H2_FLAG_PRIORITY) != 0) {
                required += 5u;
            }
            return required <= length ? 0 : -EINVAL;
        case JANUS_H2_FRAME_PRIORITY:
            if (header->stream_id == 0 || length != 5u) {
                return -EINVAL;
            }
            if ((janus_h2_read_u32(payload) & 0x7fffffffu) == header->stream_id) {
                return -EINVAL;
            }
            return 0;
        case JANUS_H2_FRAME_RST_STREAM:
            return header->stream_id != 0 && length == 4u ? 0 : -EINVAL;
        case JANUS_H2_FRAME_SETTINGS:
            if (header->stream_id != 0) {
                return -EINVAL;
            }
            if ((header->flags & JANUS_H2_FLAG_ACK) != 0) {
                return length == 0 ? 0 : -EINVAL;
            }
            return length % JANUS_H2_SETTINGS_ENTRY_SIZE == 0 ? 0 : -EINVAL;
        case JANUS_H2_FRAME_PUSH_PROMISE:
            return -EINVAL;
        case JANUS_H2_FRAME_PING:
            return header->stream_id == 0 && length == 8u ? 0 : -EINVAL;
        case JANUS_H2_FRAME_GOAWAY:
            return header->stream_id == 0 && length >= 8u ? 0 : -EINVAL;
        case JANUS_H2_FRAME_WINDOW_UPDATE:
            return length == 4u && (janus_h2_read_u32(payload) & 0x7fffffffu) != 0 ? 0 : -EINVAL;
        case JANUS_H2_FRAME_CONTINUATION:
            return header->stream_id != 0 ? 0 : -EINVAL;
        default:
            return 0;
    }
}

static void janus_h2_write_u32(unsigned char *data, uint32_t value) {
    data[0] = (unsigned char)(value >> 24);
    data[1] = (unsigned char)(value >> 16);
    data[2] = (unsigned char)(value >> 8);
    data[3] = (unsigned char)value;
}

static int janus_h2_append_frame(janus_buffer_t *output, uint8_t type, uint8_t flags,
                                 uint32_t stream_id, const unsigned char *payload, size_t length) {
    janus_h2_frame_header_t header;
    unsigned char encoded[9];
    int result;

    if (output == NULL || (length != 0 && payload == NULL) || length > 0xffffffu) {
        return -EINVAL;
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

int janus_h2_goaway_encode(janus_buffer_t *output, uint32_t last_stream_id, uint32_t error_code,
                           const char *debug, size_t debug_len) {
    unsigned char payload[8];
    janus_buffer_t frame;
    int result;

    if (output == NULL || last_stream_id > 0x7fffffffu || debug_len > 0xffffffu - 8u ||
        (debug_len != 0 && debug == NULL)) {
        return -EINVAL;
    }
    if (janus_buffer_init(&frame, debug_len + 8u) != 0) {
        return -ENOMEM;
    }
    janus_h2_write_u32(payload, last_stream_id);
    janus_h2_write_u32(payload + 4, error_code);
    result = janus_buffer_append(&frame, payload, sizeof(payload));
    if (result == 0 && debug_len != 0) {
        result = janus_buffer_append(&frame, debug, debug_len);
    }
    if (result == 0) {
        result =
            janus_h2_append_frame(output, JANUS_H2_FRAME_GOAWAY, 0, 0,
                                  janus_buffer_const_data(&frame), janus_buffer_length(&frame));
    }
    janus_buffer_free(&frame);
    return result;
}

int janus_h2_goaway_parse(const unsigned char *payload, size_t length, uint32_t *last_stream_id,
                          uint32_t *error_code, const unsigned char **debug, size_t *debug_len) {
    if (payload == NULL || length < 8u || last_stream_id == NULL || error_code == NULL ||
        debug == NULL || debug_len == NULL) {
        return -EINVAL;
    }
    *last_stream_id = janus_h2_read_u32(payload) & 0x7fffffffu;
    *error_code = janus_h2_read_u32(payload + 4);
    *debug = payload + 8;
    *debug_len = length - 8u;
    return 0;
}

int janus_h2_rst_stream_encode(janus_buffer_t *output, uint32_t stream_id, uint32_t error_code) {
    unsigned char payload[4];

    if (output == NULL || stream_id == 0 || stream_id > 0x7fffffffu) {
        return -EINVAL;
    }
    janus_h2_write_u32(payload, error_code);
    return janus_h2_append_frame(output, JANUS_H2_FRAME_RST_STREAM, 0, stream_id, payload,
                                 sizeof(payload));
}

int janus_h2_window_update_encode(janus_buffer_t *output, uint32_t stream_id, uint32_t increment) {
    unsigned char payload[4];

    if (output == NULL || stream_id > 0x7fffffffu || increment == 0 || increment > 0x7fffffffu) {
        return -EINVAL;
    }
    janus_h2_write_u32(payload, increment);
    return janus_h2_append_frame(output, JANUS_H2_FRAME_WINDOW_UPDATE, 0, stream_id, payload,
                                 sizeof(payload));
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
    if (string_len > length - *position) {
        return -EINVAL;
    }
    if (huffman) {
        int huffman_result =
            janus_h2_huffman_decode(data + *position, (size_t)string_len, out, out_len);

        if (huffman_result != 0) {
            return huffman_result;
        }
        *position += (size_t)string_len;
        return 0;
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
    char *name_copy;
    char *value_copy;

    if (*count >= capacity || *total > max_header_list || entry_size > max_header_list - *total ||
        name_len > sizeof(janus_h2_field_scratch) - janus_h2_field_used ||
        value_len > sizeof(janus_h2_field_scratch) - janus_h2_field_used - name_len) {
        return -E2BIG;
    }
    name_copy = (char *)janus_h2_field_scratch + janus_h2_field_used;
    memcpy(name_copy, name, name_len);
    janus_h2_field_used += name_len;
    value_copy = (char *)janus_h2_field_scratch + janus_h2_field_used;
    memcpy(value_copy, value, value_len);
    janus_h2_field_used += value_len;

    fields[*count].name = name_copy;
    fields[*count].name_len = name_len;
    fields[*count].value = value_copy;
    fields[*count].value_len = value_len;
    *count += 1u;
    *total += entry_size;
    return 0;
}

int janus_h2_hpack_decode_context(janus_h2_hpack_context_t *context, const unsigned char *data,
                                  size_t length, janus_h2_header_field_t *fields, size_t capacity,
                                  size_t *count, size_t *consumed, size_t max_header_list) {
    size_t position = 0;
    size_t total = 0;
    int result = 0;

    if (context == NULL || data == NULL || fields == NULL || count == NULL || consumed == NULL ||
        max_header_list == 0) {
        return -EINVAL;
    }
    *count = 0;
    janus_h2_field_used = 0;
    janus_h2_huffman_used = 0;

    while (position < length) {
        uint8_t first = data[position];
        uint64_t index;
        const janus_h2_static_entry_t *entry = NULL;
        const janus_h2_hpack_dynamic_entry_t *dynamic_entry = NULL;
        const char *name = NULL;
        size_t name_len = 0;
        const char *value = NULL;
        size_t value_len = 0;
        bool incremental = false;

        if ((first & 0x80u) != 0) {
            result = janus_h2_hpack_decode_int(data, length, &position, 7, &index);
        } else if ((first & 0xc0u) == 0x40u) {
            incremental = true;
            result = janus_h2_hpack_decode_int(data, length, &position, 6, &index);
        } else if ((first & 0xf0u) == 0x00u || (first & 0xf0u) == 0x10u) {
            result = janus_h2_hpack_decode_int(data, length, &position, 4, &index);
        } else if ((first & 0xe0u) == 0x20u) {
            uint64_t max_size;

            result = janus_h2_hpack_decode_int(data, length, &position, 5, &max_size);
            if (result != 0) {
                break;
            }
            result = janus_h2_hpack_dynamic_resize(context, (size_t)max_size);
            if (result != 0) {
                break;
            }
            continue;
        } else {
            result = -ENOTSUP;
            break;
        }
        if (result != 0) {
            break;
        }

        if ((first & 0x80u) != 0 || index != 0) {
            entry = janus_h2_static_entry(index);
            if (entry == NULL) {
                dynamic_entry = janus_h2_hpack_dynamic_get(context, index);
                if (dynamic_entry == NULL) {
                    result = -EINVAL;
                    break;
                }
                name = dynamic_entry->name;
                name_len = dynamic_entry->name_len;
                value = dynamic_entry->value;
                value_len = dynamic_entry->value_len;
            } else {
                name = entry->name;
                name_len = strlen(entry->name);
                value = entry->value;
                value_len = strlen(entry->value);
            }
        }

        if ((first & 0x80u) == 0) {
            if (index == 0) {
                result = janus_h2_hpack_decode_string(data, length, &position, &name, &name_len);
                if (result != 0) {
                    break;
                }
            }
            result = janus_h2_hpack_decode_string(data, length, &position, &value, &value_len);
            if (result != 0) {
                break;
            }
        }

        result = janus_h2_hpack_append(fields, capacity, count, &total, max_header_list, name,
                                       name_len, value, value_len);
        if (result != 0) {
            break;
        }
        if (incremental) {
            result = janus_h2_hpack_dynamic_add(
                context, fields[*count - 1u].name, fields[*count - 1u].name_len,
                fields[*count - 1u].value, fields[*count - 1u].value_len);
            if (result != 0) {
                break;
            }
        }
    }

    *consumed = position;
    return result;
}

int janus_h2_hpack_decode(const unsigned char *data, size_t length, janus_h2_header_field_t *fields,
                          size_t capacity, size_t *count, size_t *consumed,
                          size_t max_header_list) {
    janus_h2_hpack_context_t *context = NULL;
    int result = janus_h2_hpack_context_init(&context, 4096);
    if (result != 0) {
        return result;
    }
    result = janus_h2_hpack_decode_context(context, data, length, fields, capacity, count, consumed,
                                           max_header_list);
    janus_h2_hpack_context_destroy(context);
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
    size_t bit_length = 0;
    size_t huffman_length;
    size_t index;
    uint64_t accumulator = 0;
    unsigned bits = 0;
    int result;

    for (index = 0; index < length; index++) {
        bit_length += janus_h2_huffman_lengths[(unsigned char)data[index]];
    }
    huffman_length = (bit_length + 7u) / 8u;
    if (length != 0 && huffman_length < length) {
        result = janus_h2_hpack_encode_int(output, 0x80u, 7, huffman_length);
        if (result != 0) {
            return result;
        }
        for (index = 0; index < length; index++) {
            unsigned symbol = (unsigned char)data[index];
            unsigned symbol_bits = janus_h2_huffman_lengths[symbol];

            accumulator = (accumulator << symbol_bits) | janus_h2_huffman_codes[symbol];
            bits += symbol_bits;
            while (bits >= 8u) {
                bits -= 8u;
                result = janus_buffer_append_byte(output, (unsigned char)(accumulator >> bits));
                if (result != 0) {
                    return result;
                }
            }
        }
        if (bits != 0u) {
            accumulator = (accumulator << (8u - bits)) | ((1u << (8u - bits)) - 1u);
            return janus_buffer_append_byte(output, (unsigned char)accumulator);
        }
        return 0;
    }

    result = janus_h2_hpack_encode_int(output, 0, 7, length);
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

static uint64_t janus_h2_hpack_dynamic_find_exact(const janus_h2_hpack_context_t *context,
                                                  const char *name, size_t name_len,
                                                  const char *value, size_t value_len) {
    size_t index;

    for (index = 0; index < context->count; index++) {
        const janus_h2_hpack_dynamic_entry_t *entry = &context->entries[index];

        if (entry->name_len == name_len && memcmp(entry->name, name, name_len) == 0 &&
            entry->value_len == value_len && memcmp(entry->value, value, value_len) == 0) {
            return 62u + index;
        }
    }
    return 0;
}

static uint64_t janus_h2_hpack_dynamic_find_name(const janus_h2_hpack_context_t *context,
                                                 const char *name, size_t name_len) {
    size_t index;

    for (index = 0; index < context->count; index++) {
        const janus_h2_hpack_dynamic_entry_t *entry = &context->entries[index];

        if (entry->name_len == name_len && memcmp(entry->name, name, name_len) == 0) {
            return 62u + index;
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

int janus_h2_hpack_encode_context(janus_h2_hpack_context_t *context,
                                  const janus_h2_header_field_t *fields, size_t count,
                                  janus_buffer_t *output) {
    size_t index;
    int result;

    if (context == NULL || fields == NULL || output == NULL) {
        return -EINVAL;
    }

    for (index = 0; index < count; index++) {
        const janus_h2_header_field_t *field = &fields[index];
        size_t name_index;
        uint64_t match;

        if (field->name == NULL || field->name_len == 0 ||
            !janus_http_header_value_valid(field->value, field->value_len)) {
            return -EINVAL;
        }
        if (field->name[0] != ':') {
            if (!janus_http_header_name_valid(field->name, field->name_len, false)) {
                return -EINVAL;
            }
            for (name_index = 0; name_index < field->name_len; name_index++) {
                unsigned char ch = (unsigned char)field->name[name_index];

                if (ch >= 'A' && ch <= 'Z') {
                    return -EINVAL;
                }
            }
        }
        match =
            janus_h2_hpack_find_exact(field->name, field->name_len, field->value, field->value_len);

        if (match == 0) {
            match = janus_h2_hpack_dynamic_find_exact(context, field->name, field->name_len,
                                                      field->value, field->value_len);
        }
        if (match != 0) {
            result = janus_h2_hpack_encode_int(output, 0x80u, 7, match);
            if (result != 0) {
                return result;
            }
            continue;
        }

        match = janus_h2_hpack_find_name(field->name, field->name_len);
        if (match == 0) {
            match = janus_h2_hpack_dynamic_find_name(context, field->name, field->name_len);
        }
        result = janus_h2_hpack_encode_int(output, 0x40u, 6, match);
        if (result == 0 && match == 0) {
            result = janus_h2_hpack_encode_string(output, field->name, field->name_len);
        }
        if (result == 0) {
            result = janus_h2_hpack_encode_string(output, field->value, field->value_len);
        }
        if (result == 0) {
            result = janus_h2_hpack_dynamic_add(context, field->name, field->name_len, field->value,
                                                field->value_len);
        }
        if (result != 0) {
            return result;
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
