#include "janus/http/router.h"

#include <errno.h>
#include <string.h>

struct janus_router {
    const janus_server_config_t *server;
};

static bool janus_router_ascii_equal_ci(const char *left, size_t left_len, const char *right,
                                        size_t right_len) {
    size_t index;

    if (left_len != right_len) {
        return false;
    }
    for (index = 0; index < left_len; index++) {
        unsigned char a = (unsigned char)left[index];
        unsigned char b = (unsigned char)right[index];

        if (a >= 'A' && a <= 'Z') {
            a = (unsigned char)(a + ('a' - 'A'));
        }
        if (b >= 'A' && b <= 'Z') {
            b = (unsigned char)(b + ('a' - 'A'));
        }
        if (a != b) {
            return false;
        }
    }
    return true;
}

static bool janus_router_host_matches(const char *request_host, size_t request_host_len,
                                      const char *pattern) {
    size_t pattern_len = strlen(pattern);

    if (request_host == NULL || request_host_len == 0) {
        return false;
    }
    if (pattern_len == 1 && pattern[0] == '*') {
        return true;
    }
    if (pattern_len >= 2 && pattern[0] == '*' && pattern[1] == '.') {
        size_t suffix_len = pattern_len - 1u;

        if (request_host_len <= suffix_len) {
            return false;
        }
        return janus_router_ascii_equal_ci(request_host + (request_host_len - suffix_len),
                                           suffix_len, pattern + 1, suffix_len);
    }
    return janus_router_ascii_equal_ci(request_host, request_host_len, pattern, pattern_len);
}

static bool janus_router_path_matches(const char *request_path, size_t request_path_len,
                                      const char *pattern) {
    size_t pattern_len = strlen(pattern);

    if (request_path == NULL) {
        return false;
    }
    if (pattern_len == 1 && pattern[0] == '*') {
        return true;
    }
    if (pattern_len > 0 && pattern[pattern_len - 1u] == '*') {
        size_t prefix_len = pattern_len - 1u;

        if (request_path_len < prefix_len) {
            return false;
        }
        return memcmp(request_path, pattern, prefix_len) == 0;
    }
    return request_path_len == pattern_len && memcmp(request_path, pattern, pattern_len) == 0;
}

static const char *janus_router_method_name(const janus_http_request_t *request, size_t *length) {
    if (request->method_name != NULL) {
        *length = request->method_len;
        return request->method_name;
    }
    {
        const char *name = janus_http_method_name(request->method);
        *length = name != NULL ? strlen(name) : 0;
        return name;
    }
}

static bool janus_router_method_matches(const janus_http_request_t *request, const char *method) {
    size_t request_len;
    const char *request_name = janus_router_method_name(request, &request_len);

    if (request_name == NULL) {
        return false;
    }
    return request_len == strlen(method) && memcmp(request_name, method, request_len) == 0;
}

static bool janus_router_match_set_matches(const janus_match_set_t *match,
                                           const janus_http_request_t *request) {
    size_t index;

    if (match->host_count > 0) {
        bool matched = false;

        for (index = 0; index < match->host_count; index++) {
            if (janus_router_host_matches(request->host, request->host_len, match->hosts[index])) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }

    if (match->path_count > 0) {
        bool matched = false;

        for (index = 0; index < match->path_count; index++) {
            if (janus_router_path_matches(request->path, request->path_len, match->paths[index])) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }

    if (match->method_count > 0) {
        bool matched = false;

        for (index = 0; index < match->method_count; index++) {
            if (janus_router_method_matches(request, match->methods[index])) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }

    return true;
}

static bool janus_router_route_matches(const janus_route_config_t *route,
                                       const janus_http_request_t *request) {
    size_t index;

    if (route->match_count == 0) {
        return true;
    }

    for (index = 0; index < route->match_count; index++) {
        if (janus_router_match_set_matches(&route->matches[index], request)) {
            return true;
        }
    }
    return false;
}

janus_router_t *janus_router_create(janus_pool_t *pool, const janus_server_config_t *server,
                                    janus_error_t *error) {
    janus_router_t *router;

    if (pool == NULL || server == NULL || server->route_count == 0) {
        JANUS_ERROR_SET(error, -EINVAL, "router requires a server with routes");
        return NULL;
    }

    router = (janus_router_t *)janus_pool_alloc(pool, sizeof(*router));
    if (router == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating router");
        return NULL;
    }

    router->server = server;
    return router;
}

void janus_router_destroy(janus_router_t *router) {
    (void)router;
}

int janus_router_match(const janus_router_t *router, const janus_http_request_t *request,
                       size_t *route_index) {
    size_t index;

    if (router == NULL || request == NULL || route_index == NULL || router->server == NULL) {
        return -EINVAL;
    }

    for (index = 0; index < router->server->route_count; index++) {
        if (janus_router_route_matches(&router->server->routes[index], request)) {
            *route_index = index;
            return 0;
        }
    }
    return -ENOENT;
}

const janus_route_config_t *janus_router_route(const janus_router_t *router, size_t route_index) {
    if (router == NULL || router->server == NULL || route_index >= router->server->route_count) {
        return NULL;
    }
    return &router->server->routes[route_index];
}
