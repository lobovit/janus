#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/config/config.h"
#include "janus/core/mem_pool.h"

static int jt_caddy_load(janus_config_t *config, janus_pool_t *pool, const char *text,
                         janus_error_t *error) {
    janus_config_init(config, pool);
    return janus_config_load(config, text, strlen(text), "caddyfile", error);
}

int test_caddyfile_basic(void) {
    static const char text[] =
        "{\n"
        "    admin 127.0.0.1:2019\n"
        "    workers 4\n"
        "    master_process on\n"
        "    rlimit_nofile 4096\n"
        "    user nobody\n"
        "    group nogroup\n"
        "    log {\n"
        "        level debug\n"
        "        format json\n"
        "    }\n"
        "    limits {\n"
        "        max_body_bytes 2048\n"
        "        h2_settings_timeout_ms 1500\n"
        "        h2_idle_timeout_ms 2500\n"
        "        merge_slashes false\n"
        "    }\n"
        "    timeouts {\n"
        "        client_idle_ms 1000\n"
        "    }\n"
        "    proxy {\n"
        "        backlog 64\n"
        "    }\n"
        "}\n"
        "\n"
        "example.com:8080 {\n"
        "    respond \"hello world\" 201\n"
        "}\n"
        "\n"
        ":9090 {\n"
        "    tls cert.pem key.pem\n"
        "    tls cert2.pem key2.pem example.org *.example.net\n"
        "    tls_client_auth require_and_verify\n"
        "    tls_client_ca ca.pem\n"
        "    tls_client_crl crl.pem\n"
        "    tls_verify_depth 6\n"
        "    reverse_proxy 127.0.0.1:9000 https://127.0.0.1:9001 h2c://127.0.0.1:9002 {\n"
        "        lb_policy least_conn\n"
        "        lb_retries 2\n"
        "        lb_retry_delay_ms 250\n"
        "        lb_retry_backoff on\n"
        "        health_uri /healthz\n"
        "        health_interval_ms 5000\n"
        "        health_timeout_ms 1000\n"
        "    }\n"
        "}\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    const janus_handler_config_t *handler;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(jt_caddy_load(&config, pool, text, &error), 0);
    JT_ASSERT_STR_EQ(config.admin.listen, "127.0.0.1:2019");
    JT_ASSERT(config.admin.enabled);
    JT_ASSERT_EQ_U64(config.workers, 4);
    JT_ASSERT(config.process.master);
    JT_ASSERT_EQ_U64(config.process.rlimit_nofile, 4096);
    JT_ASSERT_EQ_U64(config.process.user_len, 6);
    JT_ASSERT_MEM_EQ(config.process.user, "nobody", 6);
    JT_ASSERT_EQ_U64(config.process.group_len, 7);
    JT_ASSERT_MEM_EQ(config.process.group, "nogroup", 7);
    JT_ASSERT_EQ_I64(config.logging.level, JANUS_LOG_DEBUG);
    JT_ASSERT(config.logging.json);
    JT_ASSERT_EQ_U64(config.limits.max_body_bytes, 2048);
    JT_ASSERT_EQ_U64(config.limits.h2_settings_timeout_ms, 1500);
    JT_ASSERT_EQ_U64(config.limits.h2_idle_timeout_ms, 2500);
    JT_ASSERT(!config.limits.merge_slashes);
    JT_ASSERT_EQ_U64(config.timeouts.client_idle_ms, 1000);
    JT_ASSERT_EQ_U64(config.proxy.backlog, 64);
    JT_ASSERT_EQ_U64(config.http.server_count, 2);

    JT_ASSERT_STR_EQ(config.http.servers[0].listen[0], "example.com:8080");
    JT_ASSERT_EQ_U64(config.http.servers[0].routes[0].match_count, 1);
    JT_ASSERT_EQ_U64(config.http.servers[0].routes[0].matches[0].host_count, 1);
    JT_ASSERT_STR_EQ(config.http.servers[0].routes[0].matches[0].hosts[0], "example.com");
    handler = &config.http.servers[0].routes[0].handlers[0];
    JT_ASSERT_EQ_I64(handler->type, JANUS_HANDLER_RESPOND);
    JT_ASSERT_EQ_I64(handler->as.respond.status, 201);
    JT_ASSERT_STR_EQ(handler->as.respond.body, "hello world");

    JT_ASSERT_STR_EQ(config.http.servers[1].listen[0], ":9090");
    JT_ASSERT(config.http.servers[1].tls_enabled);
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_cert, "cert.pem");
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_key, "key.pem");
    JT_ASSERT_EQ_I64(config.http.servers[1].tls_client_auth, JANUS_TLS_CLIENT_AUTH_REQUIRE);
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_client_ca, "ca.pem");
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_client_crl, "crl.pem");
    JT_ASSERT_EQ_U64(config.http.servers[1].tls_verify_depth, 6);
    JT_ASSERT_EQ_U64(config.http.servers[1].tls_cert_count, 1);
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_certs[0].cert, "cert2.pem");
    JT_ASSERT_EQ_U64(config.http.servers[1].tls_certs[0].name_count, 2);
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_certs[0].names[0].name, "example.org");
    JT_ASSERT_STR_EQ(config.http.servers[1].tls_certs[0].names[1].name, "*.example.net");
    JT_ASSERT_EQ_U64(config.http.servers[1].routes[0].match_count, 0);
    handler = &config.http.servers[1].routes[0].handlers[0];
    JT_ASSERT_EQ_I64(handler->type, JANUS_HANDLER_REVERSE_PROXY);
    JT_ASSERT_EQ_I64(handler->as.reverse_proxy.lb_policy, JANUS_LB_LEAST_CONN);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.upstream_count, 3);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.retries, 2);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.retry_delay_ms, 250);
    JT_ASSERT(handler->as.reverse_proxy.retry_backoff);
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.health_uri, "/healthz");
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.health_interval_ms, 5000);
    JT_ASSERT_EQ_U64(handler->as.reverse_proxy.health_timeout_ms, 1000);
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.upstreams[1].address, "127.0.0.1:9001");
    JT_ASSERT(handler->as.reverse_proxy.upstreams[1].tls);
    JT_ASSERT_STR_EQ(handler->as.reverse_proxy.upstreams[2].address, "127.0.0.1:9002");
    JT_ASSERT(handler->as.reverse_proxy.upstreams[2].h2c);
    JT_ASSERT(!handler->as.reverse_proxy.upstreams[2].tls);

    janus_pool_destroy(pool);
    return 0;
}

int test_caddyfile_path_and_defaults(void) {
    static const char path_text[] = "example.com/api/* {\n"
                                    "    reverse_proxy 127.0.0.1:9000\n"
                                    "}\n";
    static const char defaults_text[] = "localhost:8080 {\n"
                                        "    respond ok\n"
                                        "}\n";
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    const janus_handler_config_t *handler;

    JT_ASSERT_NOT_NULL(pool);
    JT_ASSERT_EQ_I64(jt_caddy_load(&config, pool, path_text, &error), 0);
    JT_ASSERT_STR_EQ(config.http.servers[0].listen[0], "example.com:80");
    JT_ASSERT_STR_EQ(config.http.servers[0].routes[0].matches[0].hosts[0], "example.com");
    JT_ASSERT_STR_EQ(config.http.servers[0].routes[0].matches[0].paths[0], "/api/*");

    janus_pool_reset(pool);
    JT_ASSERT_EQ_I64(jt_caddy_load(&config, pool, defaults_text, &error), 0);
    JT_ASSERT_STR_EQ(config.admin.listen, "127.0.0.1:2019");
    JT_ASSERT(!config.admin.enabled);
    JT_ASSERT_EQ_U64(config.workers, 0);
    JT_ASSERT_EQ_I64(config.logging.level, JANUS_LOG_INFO);
    JT_ASSERT(!config.logging.json);
    JT_ASSERT_STR_EQ(config.http.servers[0].listen[0], "localhost:8080");
    handler = &config.http.servers[0].routes[0].handlers[0];
    JT_ASSERT_EQ_I64(handler->type, JANUS_HANDLER_RESPOND);
    JT_ASSERT_STR_EQ(handler->as.respond.body, "ok");
    JT_ASSERT_EQ_I64(handler->as.respond.status, 200);

    janus_pool_destroy(pool);
    return 0;
}

int test_caddyfile_errors(void) {
    static const char *const cases[] = {
        "{\n    unknown value\n}\n",
        "{\n    workers -1\n}\n:8080 {\n    respond ok\n}\n",
        ":8080 {\n    unknown_directive value\n}\n",
        ":8080 {\n    respond ok\n",
        ":8080 {\n    reverse_proxy\n}\n",
        ":8080 {\n    reverse_proxy 127.0.0.1:9000 {\n        unknown value\n    }\n}\n",
        ":8080 {\n    respond ok 99\n}\n",
        ":8080 {\n}\n",
        "{ malformed\n",
        "example.com {\n    respond \"unterminated\n}\n",
        ":8080 {\n    tls cert.pem key.pem\n    tls cert2.pem key2.pem\n}\n",
        ":8080 {\n    tls_client_auth require\n    respond ok\n}\n",
        ":8080 {\n    tls cert.pem key.pem\n    tls_client_auth bogus\n}\n",
    };
    janus_pool_t *pool = janus_pool_create(0);
    janus_config_t config;
    janus_error_t error;
    size_t index;

    JT_ASSERT_NOT_NULL(pool);

    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++) {
        JT_ASSERT(jt_caddy_load(&config, pool, cases[index], &error) != 0);
        janus_pool_reset(pool);
    }

    janus_pool_destroy(pool);
    return 0;
}
