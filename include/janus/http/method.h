/*
 * method.h - HTTP methods and versions.
 */
#ifndef JANUS_HTTP_METHOD_H
#define JANUS_HTTP_METHOD_H

#include <stddef.h>

enum janus_http_method {
    JANUS_HTTP_METHOD_UNKNOWN = 0,
    JANUS_HTTP_METHOD_GET,
    JANUS_HTTP_METHOD_HEAD,
    JANUS_HTTP_METHOD_POST,
    JANUS_HTTP_METHOD_PUT,
    JANUS_HTTP_METHOD_DELETE,
    JANUS_HTTP_METHOD_CONNECT,
    JANUS_HTTP_METHOD_OPTIONS,
    JANUS_HTTP_METHOD_PATCH,
    JANUS_HTTP_METHOD_TRACE,
};

enum janus_http_version {
    JANUS_HTTP_VERSION_10 = 0,
    JANUS_HTTP_VERSION_11 = 1,
};

const char *janus_http_method_name(enum janus_http_method method);
enum janus_http_method janus_http_method_parse(const char *name, size_t name_len);
const char *janus_http_version_string(enum janus_http_version version);

#endif /* JANUS_HTTP_METHOD_H */
