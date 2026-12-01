#include "janus/http/status.h"

#include <stddef.h>

typedef struct janus_http_status_entry {
    int code;
    const char *reason;
} janus_http_status_entry_t;

static const janus_http_status_entry_t janus_http_status_table[] = {
    {100, "Continue"},
    {101, "Switching Protocols"},
    {200, "OK"},
    {201, "Created"},
    {202, "Accepted"},
    {204, "No Content"},
    {206, "Partial Content"},
    {300, "Multiple Choices"},
    {301, "Moved Permanently"},
    {302, "Found"},
    {303, "See Other"},
    {304, "Not Modified"},
    {307, "Temporary Redirect"},
    {308, "Permanent Redirect"},
    {400, "Bad Request"},
    {401, "Unauthorized"},
    {403, "Forbidden"},
    {404, "Not Found"},
    {405, "Method Not Allowed"},
    {408, "Request Timeout"},
    {409, "Conflict"},
    {411, "Length Required"},
    {412, "Precondition Failed"},
    {413, "Payload Too Large"},
    {414, "URI Too Long"},
    {415, "Unsupported Media Type"},
    {417, "Expectation Failed"},
    {421, "Misdirected Request"},
    {426, "Upgrade Required"},
    {429, "Too Many Requests"},
    {431, "Request Header Fields Too Large"},
    {500, "Internal Server Error"},
    {501, "Not Implemented"},
    {502, "Bad Gateway"},
    {503, "Service Unavailable"},
    {504, "Gateway Timeout"},
    {505, "HTTP Version Not Supported"},
};

const char *janus_http_status_reason(int status) {
    size_t index;

    for (index = 0; index < sizeof(janus_http_status_table) / sizeof(janus_http_status_table[0]);
         index++) {
        if (janus_http_status_table[index].code == status) {
            return janus_http_status_table[index].reason;
        }
    }
    return "Unknown";
}

bool janus_http_status_is_valid(int status) {
    return status >= 100 && status <= 599;
}

bool janus_http_status_is_error(int status) {
    return status >= 400 && status <= 599;
}

bool janus_http_status_is_informational(int status) {
    return status >= 100 && status <= 199;
}
