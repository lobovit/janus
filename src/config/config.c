#include "janus/config/config.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/config/caddyfile.h"
#include "janus/http/headers.h"
#include "janus/http/limits.h"
#include "janus/http/uri.h"

static const char *const janus_root_keys[] = {
    "workers", "admin",          "logging", "apps",  "limits",        "timeouts",
    "proxy",   "master_process", "user",    "group", "rlimit_nofile",
};
static const char *const janus_admin_keys[] = {"listen"};
static const char *const janus_limits_keys[] = {
    "max_request_line",   "max_uri_length",           "max_header_line",   "max_header_bytes",
    "max_header_count",   "max_method_length",        "max_host_length",   "max_body_bytes",
    "max_chunk_line",     "max_trailer_bytes",        "max_trailer_count", "h2_settings_timeout_ms",
    "h2_idle_timeout_ms", "allow_underscore_headers", "merge_slashes"};
static const char *const janus_timeout_keys[] = {
    "client_idle_ms", "upstream_connect_ms", "upstream_io_ms", "pool_idle_ms", "poll_interval_ms"};
static const char *const janus_proxy_keys[] = {"backlog", "max_idle_per_upstream", "max_idle_total",
                                               "max_upstream_header_bytes"};
static const char *const janus_logging_keys[] = {"level", "format"};
static const char *const janus_apps_keys[] = {"http"};
static const char *const janus_http_keys[] = {"servers"};
static const char *const janus_server_keys[] = {"listen", "routes", "tls"};
static const char *const janus_tls_keys[] = {
    "cert", "key", "client_auth", "client_ca", "client_crl", "verify_depth", "certificates"};
static const char *const janus_tls_cert_keys[] = {"cert", "key", "names"};
static const char *const janus_route_keys[] = {"match", "handle"};
static const char *const janus_match_keys[] = {"host", "path", "method"};
static const char *const janus_respond_keys[] = {"handler", "body", "status", "status_code"};
static const char *const janus_reverse_proxy_keys[] = {
    "handler",       "upstreams",  "lb_policy",          "retries",          "retry_delay_ms",
    "retry_backoff", "health_uri", "health_interval_ms", "health_timeout_ms"};
static const char *const janus_upstream_keys[] = {"address",         "dial", "weight", "max_fails",
                                                  "fail_timeout_ms", "tls",  "h2c",    "tls_verify",
                                                  "tls_server_name"};

static int janus_config_fail(janus_error_t *error, int code, const char *format, ...)
#if defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

static int janus_config_fail(janus_error_t *error, int code, const char *format, ...) {
    va_list args;

    if (error != NULL) {
        error->code = code;
        error->file = __FILE__;
        error->line = __LINE__;
        error->message[0] = '\0';
        if (format != NULL) {
            va_start(args, format);
            (void)vsnprintf(error->message, sizeof(error->message), format, args);
            va_end(args);
        }
    }
    return -1;
}

static int janus_config_check_keys(const janus_json_value_t *object, const char *const *allowed,
                                   size_t allowed_count, const char *path, janus_error_t *error) {
    const janus_json_member_t *member;

    if (object == NULL || object->type != JANUS_JSON_OBJECT) {
        return janus_config_fail(error, -EINVAL, "%s: expected object", path);
    }

    for (member = janus_json_object_first(object); member != NULL; member = member->next) {
        size_t index;
        bool found = false;

        for (index = 0; index < allowed_count; index++) {
            size_t allowed_len = strlen(allowed[index]);

            if (member->key_len == allowed_len &&
                memcmp(member->key, allowed[index], allowed_len) == 0) {
                found = true;
                break;
            }
        }

        if (!found) {
            return janus_config_fail(error, -EINVAL, "%s: unknown field '%.*s'", path,
                                     (int)member->key_len, member->key);
        }
    }
    return 0;
}

static int janus_config_get_string(const janus_json_value_t *object, const char *key,
                                   const char *path, bool required, const char **out,
                                   size_t *out_len, janus_error_t *error) {
    const janus_json_value_t *value = janus_json_object_get_cstr(object, key);

    if (value == NULL) {
        if (required) {
            return janus_config_fail(error, -EINVAL, "%s: missing '%s'", path, key);
        }
        *out = NULL;
        *out_len = 0;
        return 0;
    }

    if (!janus_json_get_string(value, out, out_len)) {
        return janus_config_fail(error, -EINVAL, "%s.%s: expected string", path, key);
    }
    return 0;
}

static int janus_config_copy_lower(janus_pool_t *pool, const char *data, size_t length,
                                   const char **out, janus_error_t *error) {
    char *copy;
    size_t index;

    copy = (char *)janus_pool_alloc(pool, length + 1u);
    if (copy == NULL) {
        return janus_config_fail(error, -ENOMEM, "out of memory copying string");
    }

    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)data[index];

        if (byte >= 'A' && byte <= 'Z') {
            byte = (unsigned char)(byte + ('a' - 'A'));
        }
        copy[index] = (char)byte;
    }
    copy[length] = '\0';
    *out = copy;
    return 0;
}

static int janus_config_string_list(janus_pool_t *pool, const janus_json_value_t *value,
                                    const char *path, bool lowercase, const char ***out,
                                    size_t *out_count, janus_error_t *error) {
    size_t count;
    const char **list;
    size_t index;

    if (value == NULL) {
        return janus_config_fail(error, -EINVAL, "%s: missing value", path);
    }

    if (value->type == JANUS_JSON_STRING) {
        count = 1;
    } else if (value->type == JANUS_JSON_ARRAY) {
        count = janus_json_array_count(value);
    } else {
        return janus_config_fail(error, -EINVAL, "%s: expected string or array of strings", path);
    }

    if (count == 0) {
        return janus_config_fail(error, -EINVAL, "%s: empty list", path);
    }

    list = (const char **)janus_pool_calloc(pool, count, sizeof(*list));
    if (list == NULL) {
        return janus_config_fail(error, -ENOMEM, "%s: out of memory", path);
    }

    for (index = 0; index < count; index++) {
        const janus_json_value_t *item =
            value->type == JANUS_JSON_STRING ? value : janus_json_array_get(value, index);
        const char *data;
        size_t length;

        if (!janus_json_get_string(item, &data, &length)) {
            return janus_config_fail(error, -EINVAL, "%s[%zu]: expected string", path, index);
        }

        if (lowercase) {
            if (janus_config_copy_lower(pool, data, length, &list[index], error) != 0) {
                return -1;
            }
        } else {
            list[index] = data;
        }
    }

    *out = list;
    *out_count = count;
    return 0;
}

static int janus_config_validate_host_pattern(janus_pool_t *pool, const char *pattern,
                                              size_t length, janus_error_t *error) {
    janus_http_limits_t limits;
    janus_error_t local;
    const char *host;
    size_t host_len;
    uint16_t port;
    bool has_port;
    const char *check = pattern;
    size_t check_len = length;
    int result;

    if (length == 0) {
        return janus_config_fail(error, -EINVAL, "empty host pattern");
    }
    if (length == 1 && pattern[0] == '*') {
        return 0;
    }
    if (length >= 2 && pattern[0] == '*' && pattern[1] == '.') {
        check = pattern + 2;
        check_len = length - 2;
        if (check_len == 0) {
            return janus_config_fail(error, -EINVAL, "invalid wildcard host pattern");
        }
    }

    janus_http_limits_defaults(&limits);
    janus_error_clear(&local);
    result = janus_http_validate_host(check, check_len, &limits, pool, &host, &host_len, &port,
                                      &has_port, &local);
    if (result != 0) {
        return janus_config_fail(error, -EINVAL, "invalid host pattern: %s", local.message);
    }
    if (has_port) {
        return janus_config_fail(error, -EINVAL, "host pattern must not include a port");
    }
    return 0;
}

static int janus_config_validate_path_pattern(const char *pattern, size_t length,
                                              janus_error_t *error) {
    size_t index;

    if (length == 0) {
        return janus_config_fail(error, -EINVAL, "empty path pattern");
    }
    if (length == 1 && pattern[0] == '*') {
        return 0;
    }
    if (pattern[0] != '/') {
        return janus_config_fail(error, -EINVAL, "path pattern must start with '/'");
    }

    for (index = 0; index < length; index++) {
        unsigned char byte = (unsigned char)pattern[index];

        if (byte == '*') {
            if (index + 1u != length) {
                return janus_config_fail(error, -EINVAL,
                                         "only a trailing '*' wildcard is supported");
            }
        } else if (byte < 0x21u || byte == 0x7fu || byte == '?' || byte == '#') {
            return janus_config_fail(error, -EINVAL, "invalid byte in path pattern");
        }
    }
    return 0;
}

static int janus_config_validate_listen_address(janus_pool_t *pool, const char *address,
                                                size_t length, const char *path,
                                                janus_error_t *error) {
    janus_http_limits_t limits;
    janus_error_t local;
    const char *host;
    size_t host_len;
    uint16_t port;
    bool has_port;
    int result;

    if (length == 0) {
        return janus_config_fail(error, -EINVAL, "%s: empty listen address", path);
    }

    if (address[0] == ':') {
        uint32_t value = 0;
        size_t index;

        if (length < 2) {
            return janus_config_fail(error, -EINVAL, "%s: missing port", path);
        }
        for (index = 1; index < length; index++) {
            unsigned char byte = (unsigned char)address[index];

            if (byte < '0' || byte > '9') {
                return janus_config_fail(error, -EINVAL, "%s: invalid port", path);
            }
            value = (value * 10u) + (uint32_t)(byte - '0');
            if (value > 65535u) {
                return janus_config_fail(error, -EINVAL, "%s: invalid port", path);
            }
        }
        if (value == 0) {
            return janus_config_fail(error, -EINVAL, "%s: invalid port", path);
        }
        return 0;
    }

    janus_http_limits_defaults(&limits);
    janus_error_clear(&local);
    result = janus_http_validate_host(address, length, &limits, pool, &host, &host_len, &port,
                                      &has_port, &local);
    if (result != 0) {
        return janus_config_fail(error, -EINVAL, "%s: invalid address: %s", path, local.message);
    }
    if (!has_port) {
        return janus_config_fail(error, -EINVAL, "%s: listen address requires a port", path);
    }
    return 0;
}

static int janus_config_parse_upstream(janus_pool_t *pool, const janus_json_value_t *value,
                                       const char *path, janus_upstream_config_t *out,
                                       janus_error_t *error) {
    const char *address = NULL;
    size_t address_len = 0;
    int64_t weight = 1;
    int64_t max_fails = 3;
    int64_t fail_timeout_ms = 10000;
    bool tls = false;
    bool h2c = false;
    bool tls_verify = true;
    const char *tls_server_name = NULL;
    size_t tls_server_name_len = 0;
    janus_http_limits_t limits;
    janus_error_t local;
    bool has_port = false;
    int result;

    if (value == NULL) {
        return janus_config_fail(error, -EINVAL, "%s: missing upstream", path);
    }

    if (value->type == JANUS_JSON_STRING) {
        if (!janus_json_get_string(value, &address, &address_len)) {
            return janus_config_fail(error, -EINVAL, "%s: expected upstream address", path);
        }
    } else if (value->type == JANUS_JSON_OBJECT) {
        const janus_json_value_t *address_value;
        const janus_json_value_t *dial_value;
        const janus_json_value_t *weight_value;
        const janus_json_value_t *max_fails_value;
        const janus_json_value_t *fail_timeout_value;
        const janus_json_value_t *tls_value;
        const janus_json_value_t *h2c_value;
        const janus_json_value_t *tls_verify_value;
        size_t name_index;

        if (janus_config_check_keys(value, janus_upstream_keys,
                                    sizeof(janus_upstream_keys) / sizeof(janus_upstream_keys[0]),
                                    path, error) != 0) {
            return -1;
        }

        address_value = janus_json_object_get_cstr(value, "address");
        dial_value = janus_json_object_get_cstr(value, "dial");
        if (address_value != NULL && dial_value != NULL) {
            return janus_config_fail(error, -EINVAL, "%s: use either 'address' or 'dial'", path);
        }
        if (address_value == NULL) {
            address_value = dial_value;
        }
        if (address_value == NULL) {
            return janus_config_fail(error, -EINVAL, "%s: missing upstream address", path);
        }
        if (!janus_json_get_string(address_value, &address, &address_len)) {
            return janus_config_fail(error, -EINVAL, "%s: upstream address must be a string", path);
        }

        weight_value = janus_json_object_get_cstr(value, "weight");
        if (weight_value != NULL) {
            if (!janus_json_get_int(weight_value, &weight)) {
                return janus_config_fail(error, -EINVAL, "%s: weight must be an integer", path);
            }
        }

        max_fails_value = janus_json_object_get_cstr(value, "max_fails");
        if (max_fails_value != NULL) {
            if (!janus_json_get_int(max_fails_value, &max_fails)) {
                return janus_config_fail(error, -EINVAL, "%s: max_fails must be an integer", path);
            }
        }

        fail_timeout_value = janus_json_object_get_cstr(value, "fail_timeout_ms");
        if (fail_timeout_value != NULL) {
            if (!janus_json_get_int(fail_timeout_value, &fail_timeout_ms)) {
                return janus_config_fail(error, -EINVAL, "%s: fail_timeout_ms must be an integer",
                                         path);
            }
        }

        tls_value = janus_json_object_get_cstr(value, "tls");
        if (tls_value != NULL && !janus_json_get_bool(tls_value, &tls)) {
            return janus_config_fail(error, -EINVAL, "%s: tls must be a boolean", path);
        }
        h2c_value = janus_json_object_get_cstr(value, "h2c");
        if (h2c_value != NULL && !janus_json_get_bool(h2c_value, &h2c)) {
            return janus_config_fail(error, -EINVAL, "%s: h2c must be a boolean", path);
        }
        tls_verify_value = janus_json_object_get_cstr(value, "tls_verify");
        if (tls_verify_value != NULL && !janus_json_get_bool(tls_verify_value, &tls_verify)) {
            return janus_config_fail(error, -EINVAL, "%s: tls_verify must be a boolean", path);
        }
        if (janus_config_get_string(value, "tls_server_name", path, false, &tls_server_name,
                                    &tls_server_name_len, error) != 0) {
            return -1;
        }
        if (tls_server_name != NULL) {
            if (tls_server_name_len == 0 || tls_server_name_len > 255) {
                return janus_config_fail(error, -EINVAL, "%s: tls_server_name length out of range",
                                         path);
            }
            for (name_index = 0; name_index < tls_server_name_len; name_index++) {
                unsigned char byte = (unsigned char)tls_server_name[name_index];

                if (byte <= 0x20 || byte == 0x7f) {
                    return janus_config_fail(
                        error, -EINVAL, "%s: tls_server_name contains invalid characters", path);
                }
            }
        }
    } else {
        return janus_config_fail(error, -EINVAL, "%s: invalid upstream", path);
    }

    if (weight < 1 || weight > 100000) {
        return janus_config_fail(error, -EINVAL, "%s: weight out of range", path);
    }
    if (tls && h2c) {
        return janus_config_fail(error, -EINVAL, "%s: tls and h2c are mutually exclusive", path);
    }
    if (max_fails < 0 || max_fails > 1000) {
        return janus_config_fail(error, -EINVAL, "%s: max_fails out of range", path);
    }
    if (fail_timeout_ms < 0 || fail_timeout_ms > 3600000) {
        return janus_config_fail(error, -EINVAL, "%s: fail_timeout_ms out of range", path);
    }

    janus_http_limits_defaults(&limits);
    janus_error_clear(&local);
    result = janus_http_validate_host(address, address_len, &limits, pool, &out->host,
                                      &out->host_len, &out->port, &has_port, &local);
    if (result != 0) {
        return janus_config_fail(error, -EINVAL, "%s: invalid upstream address: %s", path,
                                 local.message);
    }
    if (!has_port) {
        return janus_config_fail(error, -EINVAL, "%s: upstream requires a port", path);
    }

    out->address = address;
    out->address_len = address_len;
    out->weight = (uint32_t)weight;
    out->max_fails = (uint32_t)max_fails;
    out->fail_timeout_ms = (uint32_t)fail_timeout_ms;
    out->tls = tls;
    out->h2c = h2c;
    out->tls_verify = tls_verify;
    out->tls_server_name = tls_server_name;
    out->tls_server_name_len = tls_server_name_len;
    return 0;
}

static int janus_config_parse_respond(janus_pool_t *pool, const janus_json_value_t *value,
                                      const char *path, janus_handler_config_t *out,
                                      janus_error_t *error) {
    const janus_json_value_t *status_value;
    const janus_json_value_t *status_code_value;
    int64_t status = 200;
    const char *body = "";
    size_t body_len = 0;

    (void)pool;

    if (janus_config_check_keys(value, janus_respond_keys,
                                sizeof(janus_respond_keys) / sizeof(janus_respond_keys[0]), path,
                                error) != 0) {
        return -1;
    }

    status_value = janus_json_object_get_cstr(value, "status");
    status_code_value = janus_json_object_get_cstr(value, "status_code");
    if (status_value != NULL && status_code_value != NULL) {
        return janus_config_fail(error, -EINVAL, "%s: use either 'status' or 'status_code'", path);
    }
    if (status_value == NULL) {
        status_value = status_code_value;
    }
    if (status_value != NULL && !janus_json_get_int(status_value, &status)) {
        return janus_config_fail(error, -EINVAL, "%s: status must be an integer", path);
    }
    if (status < 200 || status > 599) {
        return janus_config_fail(error, -EINVAL, "%s: status out of range", path);
    }

    if (janus_config_get_string(value, "body", path, false, &body, &body_len, error) != 0) {
        return -1;
    }
    if (body == NULL) {
        body = "";
        body_len = 0;
    }

    out->type = JANUS_HANDLER_RESPOND;
    out->as.respond.status = (int)status;
    out->as.respond.body = body;
    out->as.respond.body_len = body_len;
    return 0;
}

static int janus_config_parse_reverse_proxy(janus_pool_t *pool, const janus_json_value_t *value,
                                            const char *path, janus_handler_config_t *out,
                                            janus_error_t *error) {
    const janus_json_value_t *upstreams;
    const janus_json_value_t *lb_policy_value;
    const janus_json_value_t *retries_value;
    const janus_json_value_t *retry_delay_value;
    const janus_json_value_t *retry_backoff_value;
    const janus_json_value_t *health_interval_value;
    const janus_json_value_t *health_timeout_value;
    const char *health_uri = NULL;
    size_t health_uri_len = 0;
    int64_t retries = 0;
    int64_t retry_delay_ms = 0;
    bool retry_backoff = false;
    int64_t health_interval_ms = 10000;
    int64_t health_timeout_ms = 2000;
    size_t count;
    size_t index;
    janus_lb_policy_t policy = JANUS_LB_ROUND_ROBIN;

    if (janus_config_check_keys(value, janus_reverse_proxy_keys,
                                sizeof(janus_reverse_proxy_keys) /
                                    sizeof(janus_reverse_proxy_keys[0]),
                                path, error) != 0) {
        return -1;
    }

    upstreams = janus_json_object_get_cstr(value, "upstreams");
    if (upstreams == NULL || upstreams->type != JANUS_JSON_ARRAY ||
        janus_json_array_count(upstreams) == 0) {
        return janus_config_fail(error, -EINVAL, "%s: upstreams must be a non-empty array", path);
    }
    count = janus_json_array_count(upstreams);

    out->as.reverse_proxy.upstreams = (janus_upstream_config_t *)janus_pool_calloc(
        pool, count, sizeof(*out->as.reverse_proxy.upstreams));
    if (out->as.reverse_proxy.upstreams == NULL) {
        return janus_config_fail(error, -ENOMEM, "%s: out of memory", path);
    }
    out->as.reverse_proxy.upstream_count = count;

    for (index = 0; index < count; index++) {
        char child_path[192];

        (void)snprintf(child_path, sizeof(child_path), "%s.upstreams[%zu]", path, index);
        if (janus_config_parse_upstream(pool, janus_json_array_get(upstreams, index), child_path,
                                        &out->as.reverse_proxy.upstreams[index], error) != 0) {
            return -1;
        }
    }

    lb_policy_value = janus_json_object_get_cstr(value, "lb_policy");
    if (lb_policy_value != NULL) {
        const char *policy_name;
        size_t policy_len;

        if (!janus_json_get_string(lb_policy_value, &policy_name, &policy_len) ||
            !janus_lb_policy_parse(policy_name, policy_len, &policy)) {
            return janus_config_fail(error, -EINVAL, "%s: invalid lb_policy", path);
        }
    }

    retries_value = janus_json_object_get_cstr(value, "retries");
    if (retries_value != NULL) {
        if (!janus_json_get_int(retries_value, &retries)) {
            return janus_config_fail(error, -EINVAL, "%s: retries must be an integer", path);
        }
    }
    if (retries < 0 || retries > 10) {
        return janus_config_fail(error, -EINVAL, "%s: retries out of range", path);
    }

    retry_delay_value = janus_json_object_get_cstr(value, "retry_delay_ms");
    if (retry_delay_value != NULL) {
        if (!janus_json_get_int(retry_delay_value, &retry_delay_ms)) {
            return janus_config_fail(error, -EINVAL, "%s: retry_delay_ms must be an integer", path);
        }
    }
    if (retry_delay_ms < 0 || retry_delay_ms > 60000) {
        return janus_config_fail(error, -EINVAL, "%s: retry_delay_ms out of range", path);
    }
    retry_backoff_value = janus_json_object_get_cstr(value, "retry_backoff");
    if (retry_backoff_value != NULL && !janus_json_get_bool(retry_backoff_value, &retry_backoff)) {
        return janus_config_fail(error, -EINVAL, "%s: retry_backoff must be a boolean", path);
    }

    if (janus_config_get_string(value, "health_uri", path, false, &health_uri, &health_uri_len,
                                error) != 0) {
        return -1;
    }
    if (health_uri != NULL) {
        if (health_uri_len == 0 || health_uri_len > 2048) {
            return janus_config_fail(error, -EINVAL, "%s: health_uri length out of range", path);
        }
        if (health_uri[0] != '/') {
            return janus_config_fail(error, -EINVAL, "%s: health_uri must start with '/'", path);
        }
        for (index = 0; index < health_uri_len; index++) {
            unsigned char byte = (unsigned char)health_uri[index];

            if (byte <= 0x20 || byte == 0x7f) {
                return janus_config_fail(error, -EINVAL,
                                         "%s: health_uri contains invalid characters", path);
            }
        }
    }

    health_interval_value = janus_json_object_get_cstr(value, "health_interval_ms");
    if (health_interval_value != NULL &&
        !janus_json_get_int(health_interval_value, &health_interval_ms)) {
        return janus_config_fail(error, -EINVAL, "%s: health_interval_ms must be an integer", path);
    }
    health_timeout_value = janus_json_object_get_cstr(value, "health_timeout_ms");
    if (health_timeout_value != NULL &&
        !janus_json_get_int(health_timeout_value, &health_timeout_ms)) {
        return janus_config_fail(error, -EINVAL, "%s: health_timeout_ms must be an integer", path);
    }
    if (health_interval_ms < 100 || health_interval_ms > 3600000) {
        return janus_config_fail(error, -EINVAL, "%s: health_interval_ms out of range", path);
    }
    if (health_timeout_ms < 100 || health_timeout_ms > 60000) {
        return janus_config_fail(error, -EINVAL, "%s: health_timeout_ms out of range", path);
    }

    out->type = JANUS_HANDLER_REVERSE_PROXY;
    out->as.reverse_proxy.lb_policy = policy;
    out->as.reverse_proxy.retries = (uint32_t)retries;
    out->as.reverse_proxy.retry_delay_ms = (uint32_t)retry_delay_ms;
    out->as.reverse_proxy.retry_backoff = retry_backoff;
    out->as.reverse_proxy.health_uri = health_uri;
    out->as.reverse_proxy.health_uri_len = health_uri_len;
    out->as.reverse_proxy.health_interval_ms = (uint32_t)health_interval_ms;
    out->as.reverse_proxy.health_timeout_ms = (uint32_t)health_timeout_ms;
    return 0;
}

static int janus_config_parse_handler(janus_pool_t *pool, const janus_json_value_t *value,
                                      const char *path, janus_handler_config_t *out,
                                      janus_error_t *error) {
    const char *handler = NULL;
    size_t handler_len = 0;

    if (value == NULL || value->type != JANUS_JSON_OBJECT) {
        return janus_config_fail(error, -EINVAL, "%s: expected handler object", path);
    }
    if (janus_config_get_string(value, "handler", path, true, &handler, &handler_len, error) != 0) {
        return -1;
    }
    if (handler == NULL) {
        return janus_config_fail(error, -EINVAL, "%s: missing handler", path);
    }

    if (handler_len == 7 && memcmp(handler, "respond", 7) == 0) {
        return janus_config_parse_respond(pool, value, path, out, error);
    }
    if (handler_len == 13 && memcmp(handler, "reverse_proxy", 13) == 0) {
        return janus_config_parse_reverse_proxy(pool, value, path, out, error);
    }
    return janus_config_fail(error, -EINVAL, "%s: unknown handler '%.*s'", path, (int)handler_len,
                             handler);
}

static int janus_config_parse_match_set(janus_pool_t *pool, const janus_json_value_t *value,
                                        const char *path, janus_match_set_t *out,
                                        janus_error_t *error) {
    const janus_json_value_t *hosts;
    const janus_json_value_t *paths;
    const janus_json_value_t *methods;
    size_t index;

    if (janus_config_check_keys(value, janus_match_keys,
                                sizeof(janus_match_keys) / sizeof(janus_match_keys[0]), path,
                                error) != 0) {
        return -1;
    }

    hosts = janus_json_object_get_cstr(value, "host");
    if (hosts != NULL) {
        if (janus_config_string_list(pool, hosts, path, true, &out->hosts, &out->host_count,
                                     error) != 0) {
            return -1;
        }
        for (index = 0; index < out->host_count; index++) {
            if (janus_config_validate_host_pattern(pool, out->hosts[index],
                                                   strlen(out->hosts[index]), error) != 0) {
                return -1;
            }
        }
    }

    paths = janus_json_object_get_cstr(value, "path");
    if (paths != NULL) {
        if (janus_config_string_list(pool, paths, path, false, &out->paths, &out->path_count,
                                     error) != 0) {
            return -1;
        }
        for (index = 0; index < out->path_count; index++) {
            if (janus_config_validate_path_pattern(out->paths[index], strlen(out->paths[index]),
                                                   error) != 0) {
                return -1;
            }
        }
    }

    methods = janus_json_object_get_cstr(value, "method");
    if (methods != NULL) {
        if (janus_config_string_list(pool, methods, path, false, &out->methods, &out->method_count,
                                     error) != 0) {
            return -1;
        }
        for (index = 0; index < out->method_count; index++) {
            if (!janus_http_header_name_valid(out->methods[index], strlen(out->methods[index]),
                                              true)) {
                return janus_config_fail(error, -EINVAL, "%s: invalid method", path);
            }
        }
    }

    return 0;
}

static int janus_config_parse_route(janus_pool_t *pool, const janus_json_value_t *value,
                                    const char *path, janus_route_config_t *out,
                                    janus_error_t *error) {
    const janus_json_value_t *matches;
    const janus_json_value_t *handlers;
    size_t count;
    size_t index;

    if (janus_config_check_keys(value, janus_route_keys,
                                sizeof(janus_route_keys) / sizeof(janus_route_keys[0]), path,
                                error) != 0) {
        return -1;
    }

    handlers = janus_json_object_get_cstr(value, "handle");
    if (handlers == NULL || handlers->type != JANUS_JSON_ARRAY ||
        janus_json_array_count(handlers) == 0) {
        return janus_config_fail(error, -EINVAL, "%s: handle must be a non-empty array", path);
    }
    count = janus_json_array_count(handlers);
    out->handlers =
        (janus_handler_config_t *)janus_pool_calloc(pool, count, sizeof(*out->handlers));
    if (out->handlers == NULL) {
        return janus_config_fail(error, -ENOMEM, "%s: out of memory", path);
    }
    out->handler_count = count;

    for (index = 0; index < count; index++) {
        char child_path[192];

        (void)snprintf(child_path, sizeof(child_path), "%s.handle[%zu]", path, index);
        if (janus_config_parse_handler(pool, janus_json_array_get(handlers, index), child_path,
                                       &out->handlers[index], error) != 0) {
            return -1;
        }
    }

    matches = janus_json_object_get_cstr(value, "match");
    if (matches != NULL) {
        if (matches->type != JANUS_JSON_ARRAY || janus_json_array_count(matches) == 0) {
            return janus_config_fail(error, -EINVAL, "%s: match must be a non-empty array", path);
        }
        count = janus_json_array_count(matches);
        out->matches = (janus_match_set_t *)janus_pool_calloc(pool, count, sizeof(*out->matches));
        if (out->matches == NULL) {
            return janus_config_fail(error, -ENOMEM, "%s: out of memory", path);
        }
        out->match_count = count;

        for (index = 0; index < count; index++) {
            char child_path[192];

            (void)snprintf(child_path, sizeof(child_path), "%s.match[%zu]", path, index);
            if (janus_config_parse_match_set(pool, janus_json_array_get(matches, index), child_path,
                                             &out->matches[index], error) != 0) {
                return -1;
            }
        }
    }

    return 0;
}

static int janus_config_parse_server(janus_pool_t *pool, const janus_json_value_t *value,
                                     const char *path, janus_server_config_t *out,
                                     janus_error_t *error) {
    const janus_json_value_t *listen;
    const janus_json_value_t *routes;
    const janus_json_value_t *tls_value;
    size_t count;
    size_t index;

    if (janus_config_check_keys(value, janus_server_keys,
                                sizeof(janus_server_keys) / sizeof(janus_server_keys[0]), path,
                                error) != 0) {
        return -1;
    }

    listen = janus_json_object_get_cstr(value, "listen");
    if (listen == NULL) {
        return janus_config_fail(error, -EINVAL, "%s: missing listen", path);
    }
    if (janus_config_string_list(pool, listen, path, false, &out->listen, &out->listen_count,
                                 error) != 0) {
        return -1;
    }
    for (index = 0; index < out->listen_count; index++) {
        char child_path[192];

        (void)snprintf(child_path, sizeof(child_path), "%s.listen[%zu]", path, index);
        if (janus_config_validate_listen_address(
                pool, out->listen[index], strlen(out->listen[index]), child_path, error) != 0) {
            return -1;
        }
    }

    tls_value = janus_json_object_get_cstr(value, "tls");
    if (tls_value != NULL) {
        const char *tls_cert = NULL;
        const char *tls_key = NULL;
        const char *client_auth = NULL;
        const char *client_ca = NULL;
        const char *client_crl = NULL;
        size_t tls_cert_len = 0;
        size_t tls_key_len = 0;
        size_t client_auth_len = 0;
        size_t client_ca_len = 0;
        size_t client_crl_len = 0;
        janus_tls_client_auth_t auth_mode = JANUS_TLS_CLIENT_AUTH_NONE;
        int64_t verify_depth = 4;
        const janus_json_value_t *certificates;
        char tls_path[192];

        if (tls_value->type != JANUS_JSON_OBJECT) {
            return janus_config_fail(error, -EINVAL, "%s: tls must be an object", path);
        }
        if (janus_config_check_keys(tls_value, janus_tls_keys,
                                    sizeof(janus_tls_keys) / sizeof(janus_tls_keys[0]), path,
                                    error) != 0) {
            return -1;
        }
        (void)snprintf(tls_path, sizeof(tls_path), "%s.tls.cert", path);
        if (janus_config_get_string(tls_value, "cert", tls_path, false, &tls_cert, &tls_cert_len,
                                    error) != 0) {
            return -1;
        }
        (void)snprintf(tls_path, sizeof(tls_path), "%s.tls.key", path);
        if (janus_config_get_string(tls_value, "key", tls_path, false, &tls_key, &tls_key_len,
                                    error) != 0) {
            return -1;
        }
        if ((tls_cert == NULL) != (tls_key == NULL)) {
            return janus_config_fail(error, -EINVAL, "%s: tls cert and key must be paired", path);
        }
        if (tls_cert != NULL &&
            (tls_cert_len == 0 || tls_cert_len > 4096 || tls_key_len == 0 || tls_key_len > 4096)) {
            return janus_config_fail(error, -EINVAL, "%s: invalid tls path", path);
        }
        (void)snprintf(tls_path, sizeof(tls_path), "%s.tls.client_auth", path);
        if (janus_config_get_string(tls_value, "client_auth", tls_path, false, &client_auth,
                                    &client_auth_len, error) != 0) {
            return -1;
        }
        if (client_auth != NULL) {
            if (client_auth_len == 4 && memcmp(client_auth, "none", 4) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_NONE;
            } else if (client_auth_len == 7 && memcmp(client_auth, "request", 7) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_REQUEST;
            } else if (client_auth_len == 7 && memcmp(client_auth, "require", 7) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_REQUIRE;
            } else if (client_auth_len == 14 && memcmp(client_auth, "optional_no_ca", 14) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_OPTIONAL_NO_CA;
            } else if (client_auth_len == 11 && memcmp(client_auth, "request_any", 11) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_REQUEST_ANY;
            } else if (client_auth_len == 11 && memcmp(client_auth, "require_any", 11) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_REQUIRE_ANY;
            } else if (client_auth_len == 15 && memcmp(client_auth, "verify_if_given", 15) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_REQUEST;
            } else if (client_auth_len == 18 &&
                       memcmp(client_auth, "require_and_verify", 18) == 0) {
                auth_mode = JANUS_TLS_CLIENT_AUTH_REQUIRE;
            } else {
                return janus_config_fail(
                    error, -EINVAL,
                    "%s.tls.client_auth: expected none, request, require, optional_no_ca, "
                    "request_any, require_any, verify_if_given or require_and_verify",
                    path);
            }
        }
        (void)snprintf(tls_path, sizeof(tls_path), "%s.tls.client_ca", path);
        if (janus_config_get_string(tls_value, "client_ca", tls_path, false, &client_ca,
                                    &client_ca_len, error) != 0) {
            return -1;
        }
        if (client_ca != NULL && (client_ca_len == 0 || client_ca_len > 4096)) {
            return janus_config_fail(error, -EINVAL, "%s: invalid tls client_ca path", path);
        }
        if ((auth_mode == JANUS_TLS_CLIENT_AUTH_REQUEST ||
             auth_mode == JANUS_TLS_CLIENT_AUTH_REQUIRE) &&
            client_ca == NULL) {
            return janus_config_fail(error, -EINVAL, "%s: tls client_auth requires client_ca",
                                     path);
        }
        if (auth_mode == JANUS_TLS_CLIENT_AUTH_NONE && client_ca != NULL) {
            return janus_config_fail(error, -EINVAL, "%s: tls client_ca requires client_auth",
                                     path);
        }
        (void)snprintf(tls_path, sizeof(tls_path), "%s.tls.client_crl", path);
        if (janus_config_get_string(tls_value, "client_crl", tls_path, false, &client_crl,
                                    &client_crl_len, error) != 0) {
            return -1;
        }
        if (client_crl != NULL && (client_crl_len == 0 || client_crl_len > 4096)) {
            return janus_config_fail(error, -EINVAL, "%s: invalid tls client_crl path", path);
        }
        if (auth_mode == JANUS_TLS_CLIENT_AUTH_NONE && client_crl != NULL) {
            return janus_config_fail(error, -EINVAL, "%s: tls client_crl requires client_auth",
                                     path);
        }
        {
            const janus_json_value_t *depth_value =
                janus_json_object_get_cstr(tls_value, "verify_depth");

            if (depth_value != NULL && (!janus_json_get_int(depth_value, &verify_depth) ||
                                        verify_depth < 0 || verify_depth > 100)) {
                return janus_config_fail(error, -EINVAL,
                                         "%s.tls.verify_depth: expected integer in [0, 100]", path);
            }
        }

        certificates = janus_json_object_get_cstr(tls_value, "certificates");
        if (certificates != NULL) {
            size_t cert_count;
            size_t cert_index;

            if (certificates->type != JANUS_JSON_ARRAY) {
                return janus_config_fail(error, -EINVAL, "%s.tls.certificates: expected array",
                                         path);
            }
            cert_count = janus_json_array_count(certificates);
            if (cert_count == 0 || cert_count > 16u) {
                return janus_config_fail(error, -EINVAL,
                                         "%s.tls.certificates: expected 1..16 entries", path);
            }
            out->tls_certs = (janus_tls_cert_config_t *)janus_pool_calloc(pool, cert_count,
                                                                          sizeof(*out->tls_certs));
            if (out->tls_certs == NULL) {
                return janus_config_fail(error, -ENOMEM, "%s: out of memory", path);
            }
            out->tls_cert_count = cert_count;
            for (cert_index = 0; cert_index < cert_count; cert_index++) {
                const janus_json_value_t *entry = janus_json_array_get(certificates, cert_index);
                const char *entry_cert = NULL;
                const char *entry_key = NULL;
                const janus_json_value_t *names;
                size_t entry_cert_len = 0;
                size_t entry_key_len = 0;
                size_t name_count;
                size_t name_index;
                char entry_path[192];

                if (entry == NULL || entry->type != JANUS_JSON_OBJECT) {
                    return janus_config_fail(error, -EINVAL,
                                             "%s.tls.certificates[%zu]: expected object", path,
                                             cert_index);
                }
                (void)snprintf(entry_path, sizeof(entry_path), "%s.tls.certificates[%zu]", path,
                               cert_index);
                if (janus_config_check_keys(entry, janus_tls_cert_keys,
                                            sizeof(janus_tls_cert_keys) /
                                                sizeof(janus_tls_cert_keys[0]),
                                            entry_path, error) != 0) {
                    return -1;
                }
                if (janus_config_get_string(entry, "cert", entry_path, true, &entry_cert,
                                            &entry_cert_len, error) != 0 ||
                    janus_config_get_string(entry, "key", entry_path, true, &entry_key,
                                            &entry_key_len, error) != 0) {
                    return -1;
                }
                if (entry_cert_len == 0 || entry_cert_len > 4096 || entry_key_len == 0 ||
                    entry_key_len > 4096) {
                    return janus_config_fail(error, -EINVAL, "%s: invalid tls path", entry_path);
                }
                names = janus_json_object_get_cstr(entry, "names");
                if (names == NULL || names->type != JANUS_JSON_ARRAY) {
                    return janus_config_fail(error, -EINVAL, "%s.names: expected array",
                                             entry_path);
                }
                name_count = janus_json_array_count(names);
                if (name_count == 0 || name_count > 32u) {
                    return janus_config_fail(error, -EINVAL, "%s.names: expected 1..32 entries",
                                             entry_path);
                }
                out->tls_certs[cert_index].names = (janus_tls_name_t *)janus_pool_calloc(
                    pool, name_count, sizeof(*out->tls_certs[cert_index].names));
                if (out->tls_certs[cert_index].names == NULL) {
                    return janus_config_fail(error, -ENOMEM, "%s: out of memory", entry_path);
                }
                out->tls_certs[cert_index].cert = entry_cert;
                out->tls_certs[cert_index].cert_len = entry_cert_len;
                out->tls_certs[cert_index].key = entry_key;
                out->tls_certs[cert_index].key_len = entry_key_len;
                out->tls_certs[cert_index].name_count = name_count;
                for (name_index = 0; name_index < name_count; name_index++) {
                    const janus_json_value_t *name = janus_json_array_get(names, name_index);
                    const char *name_text = NULL;
                    size_t name_len = 0;

                    if (name == NULL || !janus_json_get_string(name, &name_text, &name_len) ||
                        name_len == 0 || name_len > 255) {
                        return janus_config_fail(error, -EINVAL,
                                                 "%s.names[%zu]: expected 1..255 characters",
                                                 entry_path, name_index);
                    }
                    out->tls_certs[cert_index].names[name_index].name = name_text;
                    out->tls_certs[cert_index].names[name_index].name_len = name_len;
                }
            }
            if (tls_cert == NULL) {
                tls_cert = out->tls_certs[0].cert;
                tls_cert_len = out->tls_certs[0].cert_len;
                tls_key = out->tls_certs[0].key;
                tls_key_len = out->tls_certs[0].key_len;
            }
        }
        if (tls_cert == NULL || tls_key == NULL) {
            return janus_config_fail(error, -EINVAL, "%s: tls requires cert/key or certificates",
                                     path);
        }
        out->tls_enabled = true;
        out->tls_cert = tls_cert;
        out->tls_key = tls_key;
        out->tls_client_ca = client_ca;
        out->tls_client_ca_len = client_ca_len;
        out->tls_client_crl = client_crl;
        out->tls_client_crl_len = client_crl_len;
        out->tls_client_auth = auth_mode;
        out->tls_verify_depth = (uint32_t)verify_depth;
    }

    routes = janus_json_object_get_cstr(value, "routes");
    if (routes == NULL || routes->type != JANUS_JSON_ARRAY || janus_json_array_count(routes) == 0) {
        return janus_config_fail(error, -EINVAL, "%s: routes must be a non-empty array", path);
    }
    count = janus_json_array_count(routes);
    out->routes = (janus_route_config_t *)janus_pool_calloc(pool, count, sizeof(*out->routes));
    if (out->routes == NULL) {
        return janus_config_fail(error, -ENOMEM, "%s: out of memory", path);
    }
    out->route_count = count;

    for (index = 0; index < count; index++) {
        char child_path[192];

        (void)snprintf(child_path, sizeof(child_path), "%s.routes[%zu]", path, index);
        if (janus_config_parse_route(pool, janus_json_array_get(routes, index), child_path,
                                     &out->routes[index], error) != 0) {
            return -1;
        }
    }

    return 0;
}

static int janus_config_parse_http(janus_pool_t *pool, const janus_json_value_t *value,
                                   janus_http_app_config_t *out, janus_error_t *error) {
    const janus_json_value_t *servers;
    size_t count;
    size_t index;

    if (janus_config_check_keys(value, janus_http_keys,
                                sizeof(janus_http_keys) / sizeof(janus_http_keys[0]), "apps.http",
                                error) != 0) {
        return -1;
    }

    servers = janus_json_object_get_cstr(value, "servers");
    if (servers == NULL || servers->type != JANUS_JSON_ARRAY ||
        janus_json_array_count(servers) == 0) {
        return janus_config_fail(error, -EINVAL, "apps.http: servers must be a non-empty array");
    }
    count = janus_json_array_count(servers);
    out->servers = (janus_server_config_t *)janus_pool_calloc(pool, count, sizeof(*out->servers));
    if (out->servers == NULL) {
        return janus_config_fail(error, -ENOMEM, "apps.http: out of memory");
    }
    out->server_count = count;

    for (index = 0; index < count; index++) {
        char path[192];

        (void)snprintf(path, sizeof(path), "apps.http.servers[%zu]", index);
        if (janus_config_parse_server(pool, janus_json_array_get(servers, index), path,
                                      &out->servers[index], error) != 0) {
            return -1;
        }
    }

    return 0;
}

static int janus_config_parse_int_field(const janus_json_value_t *object, const char *key,
                                        const char *path, int64_t min_value, int64_t max_value,
                                        int64_t *out, janus_error_t *error) {
    const janus_json_value_t *value = janus_json_object_get_cstr(object, key);
    int64_t parsed;

    if (value == NULL) {
        return 0;
    }
    if (!janus_json_get_int(value, &parsed)) {
        return janus_config_fail(error, -EINVAL, "%s.%s must be an integer", path, key);
    }
    if (parsed < min_value || parsed > max_value) {
        return janus_config_fail(error, -EINVAL, "%s.%s out of range", path, key);
    }
    *out = parsed;
    return 1;
}

static int janus_config_parse_bool_field(const janus_json_value_t *object, const char *key,
                                         const char *path, bool *out, janus_error_t *error) {
    const janus_json_value_t *value = janus_json_object_get_cstr(object, key);

    if (value == NULL) {
        return 0;
    }
    if (!janus_json_get_bool(value, out)) {
        return janus_config_fail(error, -EINVAL, "%s.%s must be a boolean", path, key);
    }
    return 1;
}

static int janus_config_assign_size(const janus_json_value_t *object, const char *key,
                                    const char *path, size_t *out, janus_error_t *error) {
    int64_t parsed = 0;
    int result = janus_config_parse_int_field(object, key, path, 1, INT64_MAX, &parsed, error);

    if (result < 0) {
        return -1;
    }
    if (result > 0) {
        if ((uint64_t)parsed > (uint64_t)SIZE_MAX) {
            return janus_config_fail(error, -EINVAL, "%s.%s is too large", path, key);
        }
        *out = (size_t)parsed;
    }
    return 0;
}

static int janus_config_assign_u32(const janus_json_value_t *object, const char *key,
                                   const char *path, int64_t min_value, int64_t max_value,
                                   uint32_t *out, janus_error_t *error) {
    int64_t parsed = 0;
    int result =
        janus_config_parse_int_field(object, key, path, min_value, max_value, &parsed, error);

    if (result < 0) {
        return -1;
    }
    if (result > 0) {
        *out = (uint32_t)parsed;
    }
    return 0;
}

static int janus_config_parse_limits(const janus_json_value_t *value, const char *path,
                                     janus_http_limits_t *out, janus_error_t *error) {
    if (value->type != JANUS_JSON_OBJECT) {
        return janus_config_fail(error, -EINVAL, "%s must be an object", path);
    }
    if (janus_config_check_keys(value, janus_limits_keys,
                                sizeof(janus_limits_keys) / sizeof(janus_limits_keys[0]), path,
                                error) != 0) {
        return -1;
    }
    if (janus_config_assign_size(value, "max_request_line", path, &out->max_request_line, error) <
            0 ||
        janus_config_assign_size(value, "max_uri_length", path, &out->max_uri_length, error) < 0 ||
        janus_config_assign_size(value, "max_header_line", path, &out->max_header_line, error) <
            0 ||
        janus_config_assign_size(value, "max_header_bytes", path, &out->max_header_bytes, error) <
            0 ||
        janus_config_assign_size(value, "max_header_count", path, &out->max_header_count, error) <
            0 ||
        janus_config_assign_size(value, "max_method_length", path, &out->max_method_length, error) <
            0 ||
        janus_config_assign_size(value, "max_host_length", path, &out->max_host_length, error) <
            0 ||
        janus_config_assign_size(value, "max_body_bytes", path, &out->max_body_bytes, error) < 0 ||
        janus_config_assign_size(value, "max_chunk_line", path, &out->max_chunk_line, error) < 0 ||
        janus_config_assign_size(value, "max_trailer_bytes", path, &out->max_trailer_bytes, error) <
            0 ||
        janus_config_assign_size(value, "max_trailer_count", path, &out->max_trailer_count, error) <
            0 ||
        janus_config_assign_u32(value, "h2_settings_timeout_ms", path, 0, 3600000,
                                &out->h2_settings_timeout_ms, error) < 0 ||
        janus_config_assign_u32(value, "h2_idle_timeout_ms", path, 0, 3600000,
                                &out->h2_idle_timeout_ms, error) < 0) {
        return -1;
    }
    if (janus_config_parse_bool_field(value, "allow_underscore_headers", path,
                                      &out->allow_underscore_headers, error) < 0 ||
        janus_config_parse_bool_field(value, "merge_slashes", path, &out->merge_slashes, error) <
            0) {
        return -1;
    }
    return 0;
}

static int janus_config_parse_timeouts(const janus_json_value_t *value, const char *path,
                                       janus_timeout_config_t *out, janus_error_t *error) {
    if (value->type != JANUS_JSON_OBJECT) {
        return janus_config_fail(error, -EINVAL, "%s must be an object", path);
    }
    if (janus_config_check_keys(value, janus_timeout_keys,
                                sizeof(janus_timeout_keys) / sizeof(janus_timeout_keys[0]), path,
                                error) != 0) {
        return -1;
    }
    if (janus_config_assign_u32(value, "client_idle_ms", path, 100, 3600000, &out->client_idle_ms,
                                error) < 0 ||
        janus_config_assign_u32(value, "upstream_connect_ms", path, 100, 60000,
                                &out->upstream_connect_ms, error) < 0 ||
        janus_config_assign_u32(value, "upstream_io_ms", path, 100, 600000, &out->upstream_io_ms,
                                error) < 0 ||
        janus_config_assign_u32(value, "pool_idle_ms", path, 100, 3600000, &out->pool_idle_ms,
                                error) < 0 ||
        janus_config_assign_u32(value, "poll_interval_ms", path, 10, 5000, &out->poll_interval_ms,
                                error) < 0) {
        return -1;
    }
    return 0;
}

static int janus_config_parse_proxy(const janus_json_value_t *value, const char *path,
                                    janus_proxy_config_t *out, janus_error_t *error) {
    if (value->type != JANUS_JSON_OBJECT) {
        return janus_config_fail(error, -EINVAL, "%s must be an object", path);
    }
    if (janus_config_check_keys(value, janus_proxy_keys,
                                sizeof(janus_proxy_keys) / sizeof(janus_proxy_keys[0]), path,
                                error) != 0) {
        return -1;
    }
    if (janus_config_assign_u32(value, "backlog", path, 1, 65535, &out->backlog, error) < 0 ||
        janus_config_assign_u32(value, "max_idle_per_upstream", path, 0, 1024,
                                &out->max_idle_per_upstream, error) < 0 ||
        janus_config_assign_u32(value, "max_idle_total", path, 0, 65536, &out->max_idle_total,
                                error) < 0 ||
        janus_config_assign_u32(value, "max_upstream_header_bytes", path, 1024, 1048576,
                                &out->max_upstream_header_bytes, error) < 0) {
        return -1;
    }
    return 0;
}
void janus_config_init(janus_config_t *config, janus_pool_t *pool) {
    if (config == NULL) {
        return;
    }

    memset(config, 0, sizeof(*config));
    config->pool = pool;
    config->admin.listen = JANUS_DEFAULT_ADMIN_LISTEN;
    config->admin.listen_len = sizeof(JANUS_DEFAULT_ADMIN_LISTEN) - 1u;
    config->admin.enabled = false;
    config->logging.level = JANUS_LOG_INFO;
    config->logging.json = false;
    config->workers = 0;
    config->process.master = false;
    config->process.rlimit_nofile = 0;
    janus_http_limits_defaults(&config->limits);
    config->timeouts.client_idle_ms = JANUS_DEFAULT_CLIENT_IDLE_MS;
    config->timeouts.upstream_connect_ms = JANUS_DEFAULT_UPSTREAM_CONNECT_MS;
    config->timeouts.upstream_io_ms = JANUS_DEFAULT_UPSTREAM_IO_MS;
    config->timeouts.pool_idle_ms = JANUS_DEFAULT_POOL_IDLE_MS;
    config->timeouts.poll_interval_ms = JANUS_DEFAULT_POLL_INTERVAL_MS;
    config->proxy.backlog = JANUS_DEFAULT_BACKLOG;
    config->proxy.max_idle_per_upstream = JANUS_DEFAULT_MAX_IDLE_PER_UPSTREAM;
    config->proxy.max_idle_total = JANUS_DEFAULT_MAX_IDLE_TOTAL;
    config->proxy.max_upstream_header_bytes = JANUS_DEFAULT_MAX_UPSTREAM_HEADER_BYTES;
}

int janus_config_from_json(janus_config_t *config, const janus_json_value_t *root,
                           janus_error_t *error) {
    const janus_json_value_t *value;
    janus_pool_t *pool;

    if (config == NULL || root == NULL || config->pool == NULL) {
        return janus_config_fail(error, -EINVAL, "invalid configuration arguments");
    }
    if (root->type != JANUS_JSON_OBJECT) {
        return janus_config_fail(error, -EINVAL, "configuration root must be an object");
    }

    pool = config->pool;
    janus_config_init(config, pool);
    config->document = root;

    if (janus_config_check_keys(root, janus_root_keys,
                                sizeof(janus_root_keys) / sizeof(janus_root_keys[0]), "config",
                                error) != 0) {
        return -1;
    }

    value = janus_json_object_get_cstr(root, "workers");
    if (value != NULL) {
        int64_t workers;

        if (!janus_json_get_int(value, &workers) || workers < 0 || workers > JANUS_MAX_WORKERS) {
            return janus_config_fail(error, -EINVAL, "workers: expected integer in [0, %d]",
                                     JANUS_MAX_WORKERS);
        }
        config->workers = (size_t)workers;
    }

    value = janus_json_object_get_cstr(root, "master_process");
    if (value != NULL) {
        bool master;

        if (!janus_json_get_bool(value, &master)) {
            return janus_config_fail(error, -EINVAL, "master_process: expected boolean");
        }
        config->process.master = master;
    }
    value = janus_json_object_get_cstr(root, "rlimit_nofile");
    if (value != NULL) {
        int64_t limit;

        if (!janus_json_get_int(value, &limit) || limit < 0 || limit > 1000000) {
            return janus_config_fail(error, -EINVAL,
                                     "rlimit_nofile: expected integer in [0, 1000000]");
        }
        config->process.rlimit_nofile = (uint32_t)limit;
    }
    if (janus_config_get_string(root, "user", "user", false, &config->process.user,
                                &config->process.user_len, error) != 0) {
        return -1;
    }
    if (janus_config_get_string(root, "group", "group", false, &config->process.group,
                                &config->process.group_len, error) != 0) {
        return -1;
    }
    if (config->process.user != NULL &&
        (config->process.user_len == 0 || config->process.user_len > 64u)) {
        return janus_config_fail(error, -EINVAL, "user: expected 1..64 characters");
    }
    if (config->process.group != NULL &&
        (config->process.group_len == 0 || config->process.group_len > 64u)) {
        return janus_config_fail(error, -EINVAL, "group: expected 1..64 characters");
    }

    value = janus_json_object_get_cstr(root, "limits");
    if (value != NULL && janus_config_parse_limits(value, "limits", &config->limits, error) != 0) {
        return -1;
    }
    value = janus_json_object_get_cstr(root, "timeouts");
    if (value != NULL &&
        janus_config_parse_timeouts(value, "timeouts", &config->timeouts, error) != 0) {
        return -1;
    }
    value = janus_json_object_get_cstr(root, "proxy");
    if (value != NULL && janus_config_parse_proxy(value, "proxy", &config->proxy, error) != 0) {
        return -1;
    }

    value = janus_json_object_get_cstr(root, "admin");
    if (value != NULL) {
        const char *listen;
        size_t listen_len;

        if (janus_config_check_keys(value, janus_admin_keys,
                                    sizeof(janus_admin_keys) / sizeof(janus_admin_keys[0]), "admin",
                                    error) != 0) {
            return -1;
        }
        if (janus_config_get_string(value, "listen", "admin", false, &listen, &listen_len, error) !=
            0) {
            return -1;
        }
        if (listen != NULL) {
            if (janus_config_validate_listen_address(pool, listen, listen_len, "admin.listen",
                                                     error) != 0) {
                return -1;
            }
            config->admin.listen = listen;
            config->admin.listen_len = listen_len;
        }
        config->admin.enabled = true;
    }

    value = janus_json_object_get_cstr(root, "logging");
    if (value != NULL) {
        const char *level;
        size_t level_len;
        const char *format;
        size_t format_len;

        if (janus_config_check_keys(value, janus_logging_keys,
                                    sizeof(janus_logging_keys) / sizeof(janus_logging_keys[0]),
                                    "logging", error) != 0) {
            return -1;
        }
        if (janus_config_get_string(value, "level", "logging", false, &level, &level_len, error) !=
            0) {
            return -1;
        }
        if (level != NULL &&
            !janus_config_parse_log_level(level, level_len, &config->logging.level)) {
            return janus_config_fail(error, -EINVAL, "logging.level: unknown level");
        }
        if (janus_config_get_string(value, "format", "logging", false, &format, &format_len,
                                    error) != 0) {
            return -1;
        }
        if (format != NULL) {
            if (format_len == 4 && memcmp(format, "json", 4) == 0) {
                config->logging.json = true;
            } else if (format_len == 4 && memcmp(format, "text", 4) == 0) {
                config->logging.json = false;
            } else {
                return janus_config_fail(error, -EINVAL, "logging.format: unknown format");
            }
        }
    }

    value = janus_json_object_get_cstr(root, "apps");
    if (value != NULL) {
        const janus_json_value_t *http;

        if (janus_config_check_keys(value, janus_apps_keys,
                                    sizeof(janus_apps_keys) / sizeof(janus_apps_keys[0]), "apps",
                                    error) != 0) {
            return -1;
        }
        http = janus_json_object_get_cstr(value, "http");
        if (http != NULL) {
            if (janus_config_parse_http(pool, http, &config->http, error) != 0) {
                return -1;
            }
            config->has_http = true;
        }
    }

    return 0;
}

int janus_config_load(janus_config_t *config, const char *text, size_t length, const char *adapter,
                      janus_error_t *error) {
    janus_json_limits_t limits;
    janus_json_value_t *root = NULL;
    int result;

    if (config == NULL || text == NULL || adapter == NULL || config->pool == NULL) {
        return janus_config_fail(error, -EINVAL, "invalid configuration load arguments");
    }

    janus_json_limits_defaults(&limits);

    if (strcmp(adapter, "json") == 0) {
        result = janus_json_parse(config->pool, text, length, &limits, &root, error);
        if (result != 0) {
            return result;
        }
    } else if (strcmp(adapter, "caddyfile") == 0) {
        janus_buffer_t adapted;

        if (janus_buffer_init(&adapted, 4096) != 0) {
            return janus_config_fail(error, -ENOMEM, "out of memory adapting Caddyfile");
        }
        result = janus_caddyfile_to_json(text, length, &limits, &adapted, error);
        if (result == 0) {
            result = janus_json_parse(config->pool, (const char *)janus_buffer_const_data(&adapted),
                                      janus_buffer_length(&adapted), &limits, &root, error);
        }
        janus_buffer_free(&adapted);
        if (result != 0) {
            return result;
        }
    } else {
        return janus_config_fail(error, -EINVAL, "unknown adapter '%s'", adapter);
    }

    return janus_config_from_json(config, root, error);
}

const char *janus_config_adapter_for_path(const char *path) {
    const char *extension;

    if (path == NULL) {
        return "caddyfile";
    }
    extension = strrchr(path, '.');
    if (extension != NULL) {
        if ((extension[1] == 'j' || extension[1] == 'J') &&
            (extension[2] == 's' || extension[2] == 'S') &&
            (extension[3] == 'o' || extension[3] == 'O') &&
            (extension[4] == 'n' || extension[4] == 'N') && extension[5] == '\0') {
            return "json";
        }
    }
    return "caddyfile";
}

int janus_config_load_file(janus_config_t *config, const char *path, const char *adapter,
                           janus_error_t *error) {
    FILE *file;
    long file_size;
    char *text;
    size_t bytes_read;
    int result;

    if (config == NULL || path == NULL) {
        return janus_config_fail(error, -EINVAL, "invalid configuration file arguments");
    }
    if (adapter == NULL) {
        adapter = janus_config_adapter_for_path(path);
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        return janus_config_fail(error, -errno, "cannot open '%s'", path);
    }

    if (fseek(file, 0, SEEK_END) != 0 || (file_size = ftell(file)) < 0 ||
        fseek(file, 0, SEEK_SET) != 0) {
        (void)fclose(file);
        return janus_config_fail(error, -EIO, "cannot size '%s'", path);
    }
    if (file_size > 8l * 1024l * 1024l) {
        (void)fclose(file);
        return janus_config_fail(error, -E2BIG, "configuration file too large");
    }

    text = (char *)malloc((size_t)file_size + 1u);
    if (text == NULL) {
        (void)fclose(file);
        return janus_config_fail(error, -ENOMEM, "out of memory reading configuration");
    }

    bytes_read = fread(text, 1, (size_t)file_size, file);
    (void)fclose(file);
    if (bytes_read != (size_t)file_size) {
        free(text);
        return janus_config_fail(error, -EIO, "cannot read '%s'", path);
    }
    text[bytes_read] = '\0';

    result = janus_config_load(config, text, bytes_read, adapter, error);
    free(text);
    return result;
}

int janus_config_to_json(const janus_config_t *config, janus_buffer_t *output, bool pretty) {
    if (config == NULL || config->document == NULL || output == NULL) {
        return -EINVAL;
    }
    return janus_json_write(config->document, output, pretty);
}

const char *janus_lb_policy_name(janus_lb_policy_t policy) {
    switch (policy) {
        case JANUS_LB_ROUND_ROBIN:
            return "round_robin";
        case JANUS_LB_WEIGHTED_ROUND_ROBIN:
            return "weighted_round_robin";
        case JANUS_LB_LEAST_CONN:
            return "least_conn";
        case JANUS_LB_IP_HASH:
            return "ip_hash";
        case JANUS_LB_RANDOM:
            return "random";
        default:
            return NULL;
    }
}

static bool janus_config_ascii_equal_ci(const char *left, size_t left_len, const char *right) {
    size_t right_len = strlen(right);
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

bool janus_lb_policy_parse(const char *name, size_t length, janus_lb_policy_t *out) {
    if (name == NULL || out == NULL) {
        return false;
    }
    if (janus_config_ascii_equal_ci(name, length, "round_robin")) {
        *out = JANUS_LB_ROUND_ROBIN;
    } else if (janus_config_ascii_equal_ci(name, length, "weighted_round_robin")) {
        *out = JANUS_LB_WEIGHTED_ROUND_ROBIN;
    } else if (janus_config_ascii_equal_ci(name, length, "least_conn")) {
        *out = JANUS_LB_LEAST_CONN;
    } else if (janus_config_ascii_equal_ci(name, length, "ip_hash")) {
        *out = JANUS_LB_IP_HASH;
    } else if (janus_config_ascii_equal_ci(name, length, "random")) {
        *out = JANUS_LB_RANDOM;
    } else {
        return false;
    }
    return true;
}

bool janus_config_parse_log_level(const char *name, size_t length, enum janus_log_level *out) {
    if (name == NULL || out == NULL) {
        return false;
    }
    if (janus_config_ascii_equal_ci(name, length, "none")) {
        *out = JANUS_LOG_NONE;
    } else if (janus_config_ascii_equal_ci(name, length, "error")) {
        *out = JANUS_LOG_ERROR;
    } else if (janus_config_ascii_equal_ci(name, length, "warn")) {
        *out = JANUS_LOG_WARN;
    } else if (janus_config_ascii_equal_ci(name, length, "info")) {
        *out = JANUS_LOG_INFO;
    } else if (janus_config_ascii_equal_ci(name, length, "debug")) {
        *out = JANUS_LOG_DEBUG;
    } else if (janus_config_ascii_equal_ci(name, length, "trace")) {
        *out = JANUS_LOG_TRACE;
    } else {
        return false;
    }
    return true;
}

const char *janus_config_log_level_name(enum janus_log_level level) {
    return janus_log_level_name(level);
}
