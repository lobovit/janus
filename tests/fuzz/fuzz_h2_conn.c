#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/http/h2.h"
#include "janus/http/h2_conn.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static int fuzz_stream_handler(void *user, const janus_h2_frame_header_t *header,
                               const unsigned char *payload, janus_buffer_t *output,
                               janus_error_t *error) {
    (void)user;
    (void)header;
    (void)payload;
    (void)output;
    (void)error;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    static const unsigned char settings[] = {0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    janus_h2_connection_t connection;
    janus_buffer_t output;
    janus_error_t error;
    size_t split;

    if (data == NULL && size != 0) {
        return 0;
    }
    if (size > 512u * 1024u) {
        return 0;
    }
    if (janus_h2_connection_init(&connection, NULL) != 0) {
        return 0;
    }
    if (janus_buffer_init(&output, 256) != 0) {
        janus_h2_connection_destroy(&connection);
        return 0;
    }
    janus_h2_connection_set_stream_handler(&connection, fuzz_stream_handler, NULL);
    janus_error_clear(&error);
    (void)janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                   JANUS_H2_PREFACE_LEN, &output, &error);
    (void)janus_h2_connection_feed(&connection, settings, sizeof(settings), &output, &error);
    janus_buffer_clear(&output);

    if (size != 0) {
        split = size / 2u;
        (void)janus_h2_connection_feed(&connection, data, split, &output, &error);
        (void)janus_h2_connection_feed(&connection, data + split, size - split, &output, &error);
    }

    janus_buffer_free(&output);
    janus_h2_connection_destroy(&connection);
    return 0;
}
