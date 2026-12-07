/*
 * config.h - Typed Janus configuration model.
 *
 * The canonical document is JSON. The Caddyfile-like adapter produces the same
 * document, and this layer validates it strictly: unknown fields, wrong types,
 * empty required collections, invalid addresses and invalid match patterns are
 * rejected before any runtime state is provisioned.
 */
#ifndef JANUS_CONFIG_CONFIG_H
#define JANUS_CONFIG_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/config/json.h"
#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/core/log.h"
#include "janus/core/mem_pool.h"
#include "janus/http/limits.h"
#include "janus/platform/tls.h"

#define JANUS_MAX_WORKERS 32
#define JANUS_DEFAULT_ADMIN_LISTEN "127.0.0.1:2019"
#define JANUS_DEFAULT_CLIENT_IDLE_MS 30000u
#define JANUS_DEFAULT_UPSTREAM_CONNECT_MS 30000u
#define JANUS_DEFAULT_UPSTREAM_IO_MS 30000u
#define JANUS_DEFAULT_POOL_IDLE_MS 30000u
#define JANUS_DEFAULT_POLL_INTERVAL_MS 500u
#define JANUS_DEFAULT_BACKLOG 128u
#define JANUS_DEFAULT_MAX_IDLE_PER_UPSTREAM 16u
#define JANUS_DEFAULT_MAX_IDLE_TOTAL 128u
#define JANUS_DEFAULT_MAX_UPSTREAM_HEADER_BYTES 65536u
#define JANUS_DEFAULT_MAX_UPSTREAM_HEADER_COUNT 100u

typedef enum janus_lb_policy {
    JANUS_LB_ROUND_ROBIN = 0,
    JANUS_LB_WEIGHTED_ROUND_ROBIN,
    JANUS_LB_LEAST_CONN,
    JANUS_LB_IP_HASH,
    JANUS_LB_RANDOM,
} janus_lb_policy_t;

typedef struct janus_upstream_config {
    const char *address;
    size_t address_len;
    const char *host;
    size_t host_len;
    uint16_t port;
    uint32_t weight;
    uint32_t max_fails;
    uint32_t fail_timeout_ms;
    bool tls;
    bool h2c;
    bool tls_verify;
    const char *tls_server_name;
    size_t tls_server_name_len;
} janus_upstream_config_t;

typedef struct janus_respond_config {
    int status;
    const char *body;
    size_t body_len;
} janus_respond_config_t;

typedef struct janus_reverse_proxy_config {
    janus_upstream_config_t *upstreams;
    size_t upstream_count;
    janus_lb_policy_t lb_policy;
    uint32_t retries;
    uint32_t retry_delay_ms;
    bool retry_backoff;
    const char *health_uri;
    size_t health_uri_len;
    uint32_t health_interval_ms;
    uint32_t health_timeout_ms;
} janus_reverse_proxy_config_t;

typedef enum janus_handler_type {
    JANUS_HANDLER_RESPOND = 0,
    JANUS_HANDLER_REVERSE_PROXY,
} janus_handler_type_t;

typedef struct janus_handler_config {
    janus_handler_type_t type;
    union {
        janus_respond_config_t respond;
        janus_reverse_proxy_config_t reverse_proxy;
    } as;
} janus_handler_config_t;

typedef struct janus_match_set {
    const char **hosts;
    size_t host_count;
    const char **paths;
    size_t path_count;
    const char **methods;
    size_t method_count;
} janus_match_set_t;

typedef struct janus_route_config {
    janus_match_set_t *matches;
    size_t match_count;
    janus_handler_config_t *handlers;
    size_t handler_count;
} janus_route_config_t;

typedef struct janus_tls_name {
    const char *name;
    size_t name_len;
} janus_tls_name_t;

typedef struct janus_tls_cert_config {
    const char *cert;
    size_t cert_len;
    const char *key;
    size_t key_len;
    janus_tls_name_t *names;
    size_t name_count;
} janus_tls_cert_config_t;

typedef struct janus_server_config {
    const char **listen;
    size_t listen_count;
    janus_route_config_t *routes;
    size_t route_count;
    bool tls_enabled;
    const char *tls_cert;
    const char *tls_key;
    janus_tls_cert_config_t *tls_certs;
    size_t tls_cert_count;
    const char *tls_client_ca;
    size_t tls_client_ca_len;
    const char *tls_client_crl;
    size_t tls_client_crl_len;
    janus_tls_client_auth_t tls_client_auth;
    uint32_t tls_verify_depth;
} janus_server_config_t;

typedef struct janus_http_app_config {
    janus_server_config_t *servers;
    size_t server_count;
} janus_http_app_config_t;

typedef struct janus_admin_config {
    const char *listen;
    size_t listen_len;
    bool enabled;
} janus_admin_config_t;

typedef struct janus_logging_config {
    enum janus_log_level level;
    bool json;
} janus_logging_config_t;

typedef struct janus_timeout_config {
    uint32_t client_idle_ms;
    uint32_t upstream_connect_ms;
    uint32_t upstream_io_ms;
    uint32_t pool_idle_ms;
    uint32_t poll_interval_ms;
} janus_timeout_config_t;

typedef struct janus_proxy_config {
    uint32_t backlog;
    uint32_t max_idle_per_upstream;
    uint32_t max_idle_total;
    uint32_t max_upstream_header_bytes;
} janus_proxy_config_t;

typedef struct janus_process_config {
    bool master;
    uint32_t rlimit_nofile;
    const char *user;
    size_t user_len;
    const char *group;
    size_t group_len;
} janus_process_config_t;

typedef struct janus_config {
    janus_pool_t *pool;
    const janus_json_value_t *document;
    janus_admin_config_t admin;
    janus_logging_config_t logging;
    janus_http_app_config_t http;
    janus_http_limits_t limits;
    janus_timeout_config_t timeouts;
    janus_proxy_config_t proxy;
    janus_process_config_t process;
    size_t workers;
    bool has_http;
} janus_config_t;

void janus_config_init(janus_config_t *config, janus_pool_t *pool);

/**
 * janus_config_from_json - Validate and convert a JSON document.
 * @config: initialized configuration with a pool.
 * @root: parsed JSON root (must be an object).
 * @error: optional error context.
 *
 * Return: 0 on success, negative errno on validation failure.
 */
int janus_config_from_json(janus_config_t *config, const janus_json_value_t *root,
                           janus_error_t *error);

/**
 * janus_config_load - Parse and validate configuration text.
 * @config: initialized configuration with a pool.
 * @text: configuration bytes.
 * @length: byte length.
 * @adapter: "json" or "caddyfile".
 * @error: optional error context.
 */
int janus_config_load(janus_config_t *config, const char *text, size_t length, const char *adapter,
                      janus_error_t *error);

int janus_config_load_file(janus_config_t *config, const char *path, const char *adapter,
                           janus_error_t *error);

/**
 * janus_config_adapter_for_path - Choose an adapter from a file extension.
 * Returns "json" for *.json, otherwise "caddyfile".
 */
const char *janus_config_adapter_for_path(const char *path);

int janus_config_to_json(const janus_config_t *config, janus_buffer_t *output, bool pretty);

const char *janus_lb_policy_name(janus_lb_policy_t policy);
bool janus_lb_policy_parse(const char *name, size_t length, janus_lb_policy_t *out);
bool janus_config_parse_log_level(const char *name, size_t length, enum janus_log_level *out);
const char *janus_config_log_level_name(enum janus_log_level level);

#endif /* JANUS_CONFIG_CONFIG_H */
