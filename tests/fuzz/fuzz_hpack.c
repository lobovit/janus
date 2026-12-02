#include <stddef.h>
#include <stdint.h>

#include "janus/http/h2.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    janus_h2_hpack_context_t *context = NULL;
    janus_h2_header_field_t fields[64];
    size_t count = 0;
    size_t consumed = 0;

    if (data == NULL && size != 0) {
        return 0;
    }
    if (janus_h2_hpack_context_init(&context, 4096) != 0) {
        return 0;
    }
    (void)janus_h2_hpack_decode_context(
        context, data, size, fields, sizeof(fields) / sizeof(fields[0]), &count, &consumed, 16384);
    janus_h2_hpack_context_destroy(context);
    return 0;
}
