#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/core/mem_pool.h"
#include "janus/http/router.h"

static janus_http_request_t jt_router_request(const char *host, const char *path,
                                              const char *method) {
    janus_http_request_t request;

    memset(&request, 0, sizeof(request));
    request.host = host;
    request.host_len = strlen(host);
    request.path = path;
    request.path_len = strlen(path);
    request.method_name = method;
    request.method_len = strlen(method);
    request.method = janus_http_method_parse(method, request.method_len);
    return request;
}

int test_router_matching(void) {
    static const char *hosts_example[] = {"example.com"};
    static const char *paths_api[] = {"/api/*"};
    static const char *methods_get[] = {"GET"};
    janus_match_set_t match0;
    janus_match_set_t match1;
    janus_handler_config_t handler;
    janus_route_config_t routes[2];
    janus_server_config_t server;
    janus_pool_t *pool = janus_pool_create(0);
    janus_router_t *router;
    janus_error_t error;
    janus_http_request_t request;
    size_t index = 99;

    JT_ASSERT_NOT_NULL(pool);

    memset(&match0, 0, sizeof(match0));
    match0.hosts = hosts_example;
    match0.host_count = 1;
    match0.paths = paths_api;
    match0.path_count = 1;
    match0.methods = methods_get;
    match0.method_count = 1;

    memset(&match1, 0, sizeof(match1));
    match1.hosts = hosts_example;
    match1.host_count = 1;

    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond.status = 200;
    handler.as.respond.body = "ok";
    handler.as.respond.body_len = 2;

    memset(routes, 0, sizeof(routes));
    routes[0].matches = &match0;
    routes[0].match_count = 1;
    routes[0].handlers = &handler;
    routes[0].handler_count = 1;
    routes[1].matches = &match1;
    routes[1].match_count = 1;
    routes[1].handlers = &handler;
    routes[1].handler_count = 1;

    memset(&server, 0, sizeof(server));
    server.routes = routes;
    server.route_count = 2;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);

    request = jt_router_request("example.com", "/api/x", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 0);

    request = jt_router_request("example.com", "/other", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 1);

    request = jt_router_request("other.com", "/api/x", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), -ENOENT);

    request = jt_router_request("example.com", "/api/x", "POST");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 1);

    JT_ASSERT(janus_router_route(router, 0) == &routes[0]);
    JT_ASSERT_NULL(janus_router_route(router, 5));

    janus_router_destroy(router);
    janus_pool_destroy(pool);
    return 0;
}

int test_router_wildcards_and_or(void) {
    static const char *hosts_wildcard[] = {"*.example.com"};
    static const char *hosts_a[] = {"a.example"};
    static const char *hosts_b[] = {"b.example"};
    static const char *paths_exact[] = {"/health"};
    janus_match_set_t wildcard_match;
    janus_match_set_t exact_match;
    janus_match_set_t or_matches[2];
    janus_handler_config_t handler;
    janus_route_config_t routes[3];
    janus_server_config_t server;
    janus_pool_t *pool = janus_pool_create(0);
    janus_router_t *router;
    janus_error_t error;
    janus_http_request_t request;
    size_t index = 99;

    JT_ASSERT_NOT_NULL(pool);

    memset(&wildcard_match, 0, sizeof(wildcard_match));
    wildcard_match.hosts = hosts_wildcard;
    wildcard_match.host_count = 1;

    memset(&exact_match, 0, sizeof(exact_match));
    exact_match.paths = paths_exact;
    exact_match.path_count = 1;

    memset(or_matches, 0, sizeof(or_matches));
    or_matches[0].hosts = hosts_a;
    or_matches[0].host_count = 1;
    or_matches[1].hosts = hosts_b;
    or_matches[1].host_count = 1;

    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond.status = 200;
    handler.as.respond.body = "ok";
    handler.as.respond.body_len = 2;

    memset(routes, 0, sizeof(routes));
    routes[0].matches = &wildcard_match;
    routes[0].match_count = 1;
    routes[0].handlers = &handler;
    routes[0].handler_count = 1;
    routes[1].matches = or_matches;
    routes[1].match_count = 2;
    routes[1].handlers = &handler;
    routes[1].handler_count = 1;
    routes[2].matches = &exact_match;
    routes[2].match_count = 1;
    routes[2].handlers = &handler;
    routes[2].handler_count = 1;

    memset(&server, 0, sizeof(server));
    server.routes = routes;
    server.route_count = 3;

    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NOT_NULL(router);

    request = jt_router_request("api.example.com", "/anything", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 0);

    request = jt_router_request("example.com", "/anything", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), -ENOENT);

    request = jt_router_request("b.example", "/anything", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 1);

    request = jt_router_request("a.example", "/anything", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 1);

    request = jt_router_request("example.com", "/health", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), 0);
    JT_ASSERT_EQ_U64(index, 2);

    request = jt_router_request("example.com", "/health/x", "GET");
    JT_ASSERT_EQ_I64(janus_router_match(router, &request, &index), -ENOENT);

    janus_router_destroy(router);
    janus_pool_destroy(pool);
    return 0;
}

int test_router_no_routes(void) {
    janus_server_config_t server;
    janus_pool_t *pool = janus_pool_create(0);
    janus_error_t error;
    janus_router_t *router;

    JT_ASSERT_NOT_NULL(pool);
    memset(&server, 0, sizeof(server));
    router = janus_router_create(pool, &server, &error);
    JT_ASSERT_NULL(router);
    JT_ASSERT(janus_error_code(&error) != 0);
    janus_pool_destroy(pool);
    return 0;
}
