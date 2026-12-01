#include "janus/core/buffer.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int janus_buffer_init(janus_buffer_t *buf, size_t initial_capacity) {
    size_t capacity;
    unsigned char *data;

    if (buf == NULL) {
        return -EINVAL;
    }

    memset(buf, 0, sizeof(*buf));
    capacity = initial_capacity == 0 ? JANUS_BUFFER_DEFAULT_CAPACITY : initial_capacity;
    data = (unsigned char *)malloc(capacity);
    if (data == NULL) {
        return -ENOMEM;
    }

    buf->data = data;
    buf->capacity = capacity;
    buf->start = 0;
    buf->end = 0;
    buf->owns_data = true;
    return 0;
}

void janus_buffer_free(janus_buffer_t *buf) {
    if (buf == NULL) {
        return;
    }

    if (buf->owns_data && buf->data != NULL) {
        free(buf->data);
    }

    memset(buf, 0, sizeof(*buf));
}

void janus_buffer_clear(janus_buffer_t *buf) {
    if (buf != NULL) {
        buf->start = 0;
        buf->end = 0;
    }
}

void janus_buffer_compact(janus_buffer_t *buf) {
    size_t length;

    if (buf == NULL || buf->data == NULL || buf->start == 0) {
        return;
    }

    length = buf->end - buf->start;
    if (length > 0) {
        memmove(buf->data, buf->data + buf->start, length);
    }
    buf->start = 0;
    buf->end = length;
}

int janus_buffer_reserve(janus_buffer_t *buf, size_t additional) {
    size_t length;
    size_t needed;
    size_t new_capacity;
    unsigned char *new_data;

    if (buf == NULL || buf->data == NULL) {
        return -EINVAL;
    }
    if (buf->start > buf->end || buf->end > buf->capacity) {
        return -EINVAL;
    }
    if (additional == 0) {
        return 0;
    }

    length = buf->end - buf->start;
    if (additional > SIZE_MAX - length) {
        return -EOVERFLOW;
    }
    needed = length + additional;

    if (additional <= buf->capacity - buf->end) {
        return 0;
    }

    janus_buffer_compact(buf);

    if (additional <= buf->capacity - buf->end) {
        return 0;
    }

    new_capacity = buf->capacity == 0 ? needed : buf->capacity;
    while (new_capacity < needed) {
        if (new_capacity > SIZE_MAX / 2u) {
            new_capacity = needed;
            break;
        }
        new_capacity *= 2u;
    }

    if (new_capacity < needed) {
        return -EOVERFLOW;
    }

    new_data = (unsigned char *)realloc(buf->data, new_capacity);
    if (new_data == NULL) {
        return -ENOMEM;
    }

    buf->data = new_data;
    buf->capacity = new_capacity;
    return 0;
}

int janus_buffer_append(janus_buffer_t *buf, const void *data, size_t length) {
    const unsigned char *source;
    uintptr_t source_address;
    uintptr_t base_address;
    bool aliases = false;
    size_t offset = 0;
    int result;

    if (buf == NULL || buf->data == NULL) {
        return -EINVAL;
    }
    if (length == 0) {
        return 0;
    }
    if (data == NULL) {
        return -EINVAL;
    }

    source = (const unsigned char *)data;
    source_address = (uintptr_t)source;
    base_address = (uintptr_t)buf->data;

    if (base_address <= UINTPTR_MAX - (uintptr_t)buf->capacity) {
        uintptr_t end_address = base_address + (uintptr_t)buf->capacity;

        if (source_address >= base_address && source_address < end_address) {
            aliases = true;
            offset = (size_t)(source_address - base_address);
        }
    }

    result = janus_buffer_reserve(buf, length);
    if (result != 0) {
        return result;
    }

    if (aliases) {
        source = buf->data + offset;
    }

    memmove(buf->data + buf->end, source, length);
    buf->end += length;
    return 0;
}

int janus_buffer_append_str(janus_buffer_t *buf, const char *text) {
    if (text == NULL) {
        return -EINVAL;
    }
    return janus_buffer_append(buf, text, strlen(text));
}

int janus_buffer_append_byte(janus_buffer_t *buf, unsigned char byte) {
    int result = janus_buffer_reserve(buf, 1);
    if (result != 0) {
        return result;
    }

    buf->data[buf->end] = byte;
    buf->end += 1u;
    return 0;
}

size_t janus_buffer_length(const janus_buffer_t *buf) {
    return buf != NULL ? buf->end - buf->start : 0;
}

size_t janus_buffer_capacity(const janus_buffer_t *buf) {
    return buf != NULL ? buf->capacity : 0;
}

unsigned char *janus_buffer_data(const janus_buffer_t *buf) {
    return (buf != NULL && buf->data != NULL) ? buf->data + buf->start : NULL;
}

const unsigned char *janus_buffer_const_data(const janus_buffer_t *buf) {
    return (buf != NULL && buf->data != NULL) ? buf->data + buf->start : NULL;
}

void janus_buffer_consume(janus_buffer_t *buf, size_t length) {
    size_t available;

    if (buf == NULL) {
        return;
    }

    available = buf->end - buf->start;
    if (length >= available) {
        buf->start = 0;
        buf->end = 0;
    } else {
        buf->start += length;
    }
}
