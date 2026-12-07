#include "janus_test.h"
#include "tests.h"

#include <stdio.h>
#include <string.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"

static int jt_config_load(janus_config_t *config, janus_pool_t *pool, const char *text,
                          const char *adapter, janus_error_t *error) {
    janus_config_init(config, pool);
    return janus_config_load(config, text, strlen(text), adapter, error);
}

int test_config_valid(void) {
    static const char text[] = "{"
                               "\"workers\":4,"
                               "\"master_process\":true,\"rlimit_nofile\":4096,"
                               "\"user\":\"nobody\",\"group\":\"nogroup\","
                               "\"limits\":{\"max_request_line\":4096,\"max_header_bytes\":8192,"
                               "\"max_body_bytes\":2048,\"h2_settings_timeout_ms\":1500,"
                               "\"h2_idle_timeout_ms\":2500,"
                               "\"allow_underscore_headers\":true,"
                               "\"merge_slashes\":false},"
                               "\"timeouts\":{\"client_idle_ms\":1000,\"upstream_connect_ms\":500,"
                               "\"upstream_io_ms\":700,\"pool_idle_ms\":900,"
                               "\"poll_interval_ms\":50},"
                               "\"proxy\":{\"backlog\":64,\"max_idle_per_upstream\":4,"
                               "\"max_idle_total\":8,\"max_upstream_header_bytes\":32768},"
                               "\"logging\":{\"level\":\"debug\",\"format\":\"json\"},"
                               "\"apps\":{\"http\":{\"servers\":[{"
                               "\"listen\":[\"127.0.0.1:8080\"],"
                               "\"routes\":[{"
                               "\"match\":[{\"host\":[\"Example.com\",\"*.example.org\"],"
                               "\"path\":[\"/api/*\"],\"method\":[\"GET\",\"POST\"]}],"
                               "\"handle\":[{\"handler\":\"reverse_proxy\","
                               "\"upstreams\":[{\"address\":\"127.0.0.1:9000\",\"weight\":2,"
                               "\"max_fails\":4,\"fail_timeout_ms\":2500,"
                               "\"tls\":true,\"tls_verify\":false,"
                               "\"tls_server_name\":\"example.com\"},"
                               "{\"address\":\"127.0.0.1:9002\",\"h2c\":true}],"
                               "\"lb_policy\":\"least_conn\",\"retries\":2,"
                               "\"retry_delay_ms\":250,\"retry_backoff\":true,"
                               "\"health_uri\":\"/health\",\"health_interval_ms\":5000,"
                               "\"health_timeout_ms\":1000}]"
                               "}]"
                               ",\"tls\":{\"cert\":\"cert.pem\",\"key\":\"key.pem\","
                               "\"client_auth\":\"require_and_verify\",\"client_ca\":\"ca.pem\","
                               "\"client_crl\":\"crl.pem\",\"verify_depth\":6,"
                               "\"certificates\":[{\"cert\":\"cert2.pem\",\"key\":\"key2.pem\","
                               "\"names\":[\"example.org\",\"*.example.net\"]}]}"
                               "}]}}}";
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    const janus_server_config_t *server;
    const janus_route_config_t *route;
    const janus_handler_config_t *handler;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(jt_config_load(&config, pool, text, "json", &error), 0);
    JT_ASSERT(config.has_http);
    JT_ASSERT_EQ_U64(config.workers, 4);
    JT_ASSERT(config.process.master);
    JT_ASSERT_EQ_U64(config.process.rlimit_nofile, 4096);
    JT_ASSERT_EQ_U64(config.process.user_len, 6);
    JT_ASSERT_MEM_EQ(config.process.user, "nobody", 6);
    JT_ASSERT_EQ_U64(config.process.group_len, 7);
    JT_ASSERT_MEM_EQ(config.process.group, "nogroup", 7);
    JT_ASSERT_EQ_I64(config.logging.level, JANUS_LOG_DEBUG);
    JT_ASSERT(config.logging.json);
    JT_ASSERT_EQ_U64(config.limits.max_request_line, 4096);
    JT_ASSERT_EQ_U64(config.limits.max_header_bytes, 8192);
    JT_ASSERT_EQ_U64(config.limits.max_body_bytes, 2048);
    JT_ASSERT_EQ_U64(config.limits.h2_settings_timeout_ms, 1500);
    JT_ASSERT_EQ_U64(config.limits.h2_idle_timeout_ms, 2500);
    JT_ASSERT(config.limits.allow_underscore_headers);
    JT_ASSERT(!config.limits.merge_slashes);
    JT_ASSERT_EQ_U64(config.timeouts.client_idle_ms, 1000);
    JT_ASSERT_EQ_U64(config.timeouts.upstream_connect_ms, 500);
    JT_ASSERT_EQ_U64(config.timeouts.upstream_io_ms, 700);
    JT_ASSERT_EQ_U64(config.timeouts.pool_idle_ms, 900);
    JT_ASSERT_EQ_U64(config.timeouts.poll_interval_ms, 50);
    JT_ASSERT_EQ_U64(config.proxy.backlog, 64);
    JT_ASSERT_EQ_U64(config.proxy.max_idle_per_upstream, 4);
    JT_ASSERT_EQ_U64(config.proxy.max_idle_total, 8);
    JT_ASSERT_EQ_U64(config.proxy.max_upstream_header_bytes, 32768);
    JT_ASSERT_STR_EQ(config.admin.listen, "127.0.0.1:2019");
    JT_ASSERT_EQ_U64(config.http.server_count, 1);

    server = &config.http.servers[0];
    JT_ASSERT_EQ_U64(server->listen_count, 1);
    JT_ASSERT_STR_EQ(server->listen[0], "127.0.0.1:8080");
    JT_ASSERT_EQ_U64(server->route_count, 1);
    JT_ASSERT(server->tls_enabled);
    JT_ASSERT_STR_EQ(server->tls_cert, "cert.pem");
    JT_ASSERT_STR_EQ(server->tls_key, "key.pem");
    JT_ASSERT_EQ_I64(server->tls_client_auth, JANUS_TLS_CLIENT_AUTH_REQUIRE);
    JT_ASSERT_STR_EQ(server->tls_client_ca, "ca.pem");
    JT_ASSERT_STR_EQ(server->tls_client_crl, "crl.pem");
    JT_ASSERT_EQ_U64(server->tls_verify_depth, 6);
    JT_ASSERT_EQ_U64(server->tls_cert_count, 1);
    JT_ASSERT_STR_EQ(server->tls_certs[0].cert, "cert2.pem");
    JT_ASSERT_STR_EQ(server->tls_certs[0].key, "key2.pem");
    JT_ASSERT_EQ_U64(server->tls_certs[0].name_count, 2);
    JT_ASSERT_STR_EQ(server->tls_certs[0].names[0].name, "example.org");
    JT_ASSERT_STR_EQ(server->tls_certs[0].names[1].name, "*.example.net");

    route = &server->routes[0];
    JT_ASSERT_EQ_U64(route->match_count, 1);
    JT_ASSERT_EQ_U64(route->matches[0].host_count, 2);
    JT_ASSERT_STR_EQ(route->matches[0].hosts[0], "example.com");
    JT_ASSERT_STR_EQ(route->matches[0].hosts[1], "*.example.org");
    JT_ASSERT_STR_EQ(route->matches[0].paths[0], "/api/*");
    JT_ASSERT_EQ_U64(route->matches[0].method_count, 2);
    JT_ASSERT_STR_EQ(route->matches[0].methods[1], "POST");

    JT_ASSERT_EQ_U64(route->handler_count, 1);
    handler = &route->handlers[0];
    JT_ASSERT_EQ_I64(handler->type, JANUS_HANDLER_REVERSE_PROXY);
    JT_ASSERT_EQ_I64(handler->as.reverse_proxy.lb_policy, JANUS_LB_LEAST_CONN);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.upstream_count, 2);
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.upstreams[0].address, "127.0.0.1:9000");
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.upstreams[0].host, "127.0.0.1");
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.upstreams[0].port, 9000);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.upstreams[0].weight, 2);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.upstreams[0].max_fails, 4);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.upstreams[0].fail_timeout_ms, 2500);
    JT_ASSERT(handler->as.reverse_proxy.upstreams[0].tls);
    JT_ASSERT(!handler->as.reverse_proxy.upstreams[0].tls_verify);
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.upstreams[0].tls_server_name, "example.com");
    JT_ASSERT(handler->as.reverse_proxy.upstreams[1].h2c);
    JT_ASSERT(!handler->as.reverse_proxy.upstreams[1].tls);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.retries, 2);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.retry_delay_ms, 250);
    JT_ASSERT(handler->as.reverse_proxy.retry_backoff);
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.health_uri, "/health");
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.health_interval_ms, 5000);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.health_timeout_ms, 1000);

    janus_pool_destroy(pool);
    return 0;
}

int test_config_respond_and_json(void) {
    static const char text[] =
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\":8080\"],"
        "\"routes\":[{\"handle\":[{\"handler\":\"respond\",\"body\":\"hello\",\"status\":201}]}]}"
        "]}}}";
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    janus_buffer_t output;
    const janus_handler_config_t *handler;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(jt_config_load(&config, pool, text, "json", &error), 0);
    JT_ASSERT_EQ_U64(config.http.server_count, 1);
    JT_ASSERT_EQ_U64(config.http.servers[0].routes[0].match_count, 0);
    handler = &config.http.servers[0].routes[0].handlers[0];
    JT_ASSERT_EQ_I64(handler->type, JANUS_HANDLER_RESPOND);
    JT_ASSERT_EQ_I64(handler->as.respond.status, 201);
    JT_ASSERT_STR_EQ(handler->as.respond.body, "hello");

    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 0), 0);
    JT_ASSERT_EQ_I64(janus_config_to_json(&config, &output, false), 0);
    JT_ASSERT(janus_buffer_length(&output) > 0);
    janus_buffer_free(&output);

    janus_pool_destroy(pool);
    return 0;
}

int test_config_errors(void) {
    static const char *const cases[] = {
        "[]",
        "{\"unknown\":1}",
        "{\"workers\":-1}",
        "{\"workers\":33}",
        "{\"workers\":1025}",
        "{\"workers\":\"four\"}",
        "{\"apps\":{\"http\":{\"servers\":[]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"routes\":[]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1\"],\"routes\":[{\"handle\":["
        "{\"handler\":\"respond\"}]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":["
        "{\"handler\":\"missing\"}]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":["
        "{\"handler\":\"respond\",\"status\":199}]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{\"match\":"
        "[],"
        "\"handle\":[{\"handler\":\"respond\"}]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":[]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":["
        "{\"handler\":\"reverse_proxy\",\"upstreams\":[{\"address\":\"127.0.0.1\"}]}]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":["
        "{\"handler\":\"reverse_proxy\",\"upstreams\":[{\"address\":\"127.0.0.1:9000\"}],"
        "\"health_uri\":\"health\"}]}]}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":["
        "{\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\"}}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":[{\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\","
        "\"key\":\"key.pem\",\"client_auth\":\"require\"}}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":[{\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\","
        "\"key\":\"key.pem\",\"client_ca\":\"ca.pem\"}}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":[{\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\","
        "\"key\":\"key.pem\",\"client_auth\":\"require\",\"client_ca\":\"ca.pem\","
        "\"verify_depth\":101}}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":[{\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\","
        "\"key\":\"key.pem\",\"client_crl\":\"crl.pem\"}}]}}}",
        "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\"127.0.0.1:8080\"],\"routes\":[{"
        "\"handle\":[{\"handler\":\"respond\"}]}],\"tls\":{\"certificates\":[{"
        "\"cert\":\"cert.pem\",\"key\":\"key.pem\"}]}}]}}}",
        "{\"logging\":{\"level\":\"bogus\"}}",
    };
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    size_t index;

    JT_ASSERT_NOT_NULL(pool);

    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
        JT_ASSERT(jt_config_load(&config, pool, cases[index], "json", &error) != 0);
        janus_pool_reset(pool);
    }

    janus_pool_destroy(pool);
    return 0;
}

int test_config_tls_client_auth_modes(void) {
    static const char *const modes[] = {"optional_no_ca", "request_any", "require_any",
                                        "verify_if_given", "require_and_verify"};
    char text[512];
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    size_t index;

    JT_ASSERT_NOT_NULL(pool);
    for (index = 0; index < sizeof(modes) / sizeof(modes[0]); index++) {
        int length = snprintf(
            text, sizeof(text),
            "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\":8080\"],\"routes\":[{\"handle\":[{"
            "\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\",\"key\":\"key.pem\","
            "\"client_auth\":\"%s\",\"client_ca\":\"ca.pem\",\"verify_depth\":6}}]}}}",
            modes[index]);

        JT_ASSERT(length > 0 && (size_t)length < sizeof(text));
        JT_ASSERT_EQ_I64(jt_config_load(&config, pool, text, "json", &error), 0);
        JT_ASSERT(config.http.servers[0].tls_client_auth != JANUS_TLS_CLIENT_AUTH_NONE);
        JT_ASSERT_EQ_U64(config.http.servers[0].tls_verify_depth, 6);
        janus_pool_reset(pool);
    }
    JT_ASSERT_EQ_I64(
        jt_config_load(&config, pool,
                       "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\":8080\"],\"routes\":[{"
                       "\"handle\":[{\"handler\":\"respond\"}]}],\"tls\":{\"cert\":\"cert.pem\","
                       "\"key\":\"key.pem\",\"client_auth\":\"optional_no_ca\"}}]}}}",
                       "json", &error),
        0);
    janus_pool_destroy(pool);
    return 0;
}

int test_config_file(void) {
    static const char text[] = "{\"apps\":{\"http\":{\"servers\":[{\"listen\":[\":8080\"],"
                               "\"routes\":[{\"handle\":[{\"handler\":\"respond\"}]}]}]}}}";
    const char *path = "build/test_config_file.json";
    FILE *file = fopen(path, "wb");
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_NOT_NULL(file);
    JT_ASSERT_EQ_U64(fwrite(text, 1, strlen(text), file), strlen(text));
    JT_ASSERT_EQ_I64(fclose(file), 0);

    janus_config_init(&config, pool);
    JT_ASSERT_EQ_I64(janus_config_load_file(&config, path, "json", &error), 0);
    JT_ASSERT(config.has_http);
    (void)remove(path);

    janus_pool_destroy(pool);
    return 0;
}
