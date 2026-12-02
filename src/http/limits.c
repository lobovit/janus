#include "janus/http/limits.h"

void janus_http_limits_defaults(janus_http_limits_t *limits) {
    if (limits == NULL) {
        return;
    }

    limits->max_request_line = 8192;
    limits->max_uri_length = 8192;
    limits->max_header_line = 8192;
    limits->max_header_bytes = 16384;
    limits->max_header_count = 100;
    limits->max_method_length = 32;
    limits->max_host_length = 255;
    limits->max_body_bytes = (size_t)1024 * (size_t)1024;
    limits->max_chunk_line = 4096;
    limits->max_trailer_bytes = 8192;
    limits->max_trailer_count = 32;
    limits->h2_settings_timeout_ms = 10000u;
    limits->h2_idle_timeout_ms = 60000u;
    limits->allow_underscore_headers = false;
    limits->merge_slashes = true;
}
