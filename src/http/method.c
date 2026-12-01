#include "janus/http/method.h"

#include <string.h>

const char *janus_http_method_name(enum janus_http_method method) {
    switch (method) {
        case JANUS_HTTP_METHOD_GET:
            return "GET";
        case JANUS_HTTP_METHOD_HEAD:
            return "HEAD";
        case JANUS_HTTP_METHOD_POST:
            return "POST";
        case JANUS_HTTP_METHOD_PUT:
            return "PUT";
        case JANUS_HTTP_METHOD_DELETE:
            return "DELETE";
        case JANUS_HTTP_METHOD_CONNECT:
            return "CONNECT";
        case JANUS_HTTP_METHOD_OPTIONS:
            return "OPTIONS";
        case JANUS_HTTP_METHOD_PATCH:
            return "PATCH";
        case JANUS_HTTP_METHOD_TRACE:
            return "TRACE";
        case JANUS_HTTP_METHOD_UNKNOWN:
        default:
            return NULL;
    }
}

enum janus_http_method janus_http_method_parse(const char *name, size_t name_len) {
    if (name == NULL) {
        return JANUS_HTTP_METHOD_UNKNOWN;
    }
    if (name_len == 3 && memcmp(name, "GET", 3) == 0) {
        return JANUS_HTTP_METHOD_GET;
    }
    if (name_len == 4 && memcmp(name, "HEAD", 4) == 0) {
        return JANUS_HTTP_METHOD_HEAD;
    }
    if (name_len == 4 && memcmp(name, "POST", 4) == 0) {
        return JANUS_HTTP_METHOD_POST;
    }
    if (name_len == 3 && memcmp(name, "PUT", 3) == 0) {
        return JANUS_HTTP_METHOD_PUT;
    }
    if (name_len == 6 && memcmp(name, "DELETE", 6) == 0) {
        return JANUS_HTTP_METHOD_DELETE;
    }
    if (name_len == 7 && memcmp(name, "CONNECT", 7) == 0) {
        return JANUS_HTTP_METHOD_CONNECT;
    }
    if (name_len == 7 && memcmp(name, "OPTIONS", 7) == 0) {
        return JANUS_HTTP_METHOD_OPTIONS;
    }
    if (name_len == 5 && memcmp(name, "PATCH", 5) == 0) {
        return JANUS_HTTP_METHOD_PATCH;
    }
    if (name_len == 5 && memcmp(name, "TRACE", 5) == 0) {
        return JANUS_HTTP_METHOD_TRACE;
    }
    return JANUS_HTTP_METHOD_UNKNOWN;
}

const char *janus_http_version_string(enum janus_http_version version) {
    return version == JANUS_HTTP_VERSION_10 ? "HTTP/1.0" : "HTTP/1.1";
}
