#include "janus/http/proxy.h"
#include "janus_test.h"
#include "tests.h"

int main(void) {
    const janus_test_case_t tests[] = {
        {"error: set and clear", test_error_set_clear},
        {"error: strerror", test_error_strerror},
        {"cli: parse", test_cli_parse},
        {"mem_pool: basic", test_mem_pool_basic},
        {"mem_pool: large", test_mem_pool_large},
        {"mem_pool: calloc overflow", test_mem_pool_calloc_overflow},
        {"mem_pool: memalign", test_mem_pool_memalign},
        {"mem_pool: reset", test_mem_pool_reset},
        {"buffer: append", test_buffer_append},
        {"buffer: consume", test_buffer_consume},
        {"buffer: alias", test_buffer_alias},
        {"buffer: overflow", test_buffer_overflow},
        {"net/io: loopback", test_net_listen_connect},
        {"thread: mutex", test_thread_mutex},
        {"deadline: basic", test_deadline_basic},
        {"http headers: basic", test_http_headers_basic},
        {"http headers: validation", test_http_headers_validation},
        {"http headers: tokens", test_http_headers_tokens},
        {"http uri: origin", test_http_uri_origin},
        {"http uri: errors", test_http_uri_errors},
        {"http uri: absolute/authority", test_http_uri_absolute},
        {"http uri: limits and merge", test_http_uri_limits_and_merge},
        {"http host: validation", test_http_validate_host},
        {"http parser: basic", test_http_parser_basic},
        {"http parser: incremental", test_http_parser_incremental},
        {"http parser: framing", test_http_parser_framing},
        {"http parser: absolute/connect/upgrade", test_http_parser_absolute_connect_upgrade},
        {"http parser: errors", test_http_parser_errors},
        {"http parser: limits", test_http_parser_limits},
        {"http body: fixed", test_http_body_fixed},
        {"http body: chunked", test_http_body_chunked},
        {"http body: errors", test_http_body_errors},
        {"http body: trailers", test_http_body_trailers},
        {"http body: pipeline", test_http_body_pipeline},
        {"http response: content-length", test_http_response_content_length},
        {"http response: chunked", test_http_response_chunked},
        {"http response: head and 204", test_http_response_head_and_204},
        {"http response: errors", test_http_response_errors},
        {"http response: error page", test_http_response_error_page},
        {"http hostile: table", test_http_hostile_table},
        {"http hostile: nul bytes", test_http_hostile_nul},
        {"json: parse basic", test_json_parse_basic},
        {"json: errors", test_json_errors},
        {"json: unicode", test_json_unicode},
        {"json: write", test_json_write},
        {"config: valid", test_config_valid},
        {"config: respond and json", test_config_respond_and_json},
        {"config: errors", test_config_errors},
        {"config: file", test_config_file},
        {"caddyfile: basic", test_caddyfile_basic},
        {"caddyfile: path and defaults", test_caddyfile_path_and_defaults},
        {"caddyfile: errors", test_caddyfile_errors},
        {"router: matching", test_router_matching},
        {"router: wildcards and or", test_router_wildcards_and_or},
        {"router: no routes", test_router_no_routes},
        {"connection: respond", test_connection_respond},
        {"connection: keep-alive", test_connection_keep_alive},
        {"connection: body and errors", test_connection_body_and_errors},
        {"connection: reverse_proxy failure", test_connection_reverse_proxy_failure},
        {"connection: reverse_proxy success", test_connection_reverse_proxy_success},
        {"connection: reverse_proxy chunked", test_connection_reverse_proxy_chunked},
        {"connection: reverse_proxy keep-alive", test_connection_reverse_proxy_keep_alive},
        {"connection: reverse_proxy pool", test_connection_reverse_proxy_pool},
        {"connection: reverse_proxy retry", test_connection_reverse_proxy_retry},
        {"connection: reverse_proxy health", test_connection_reverse_proxy_health},
        {"metrics: render", test_metrics_render},
        {"h2: frame header", test_h2_frame_header},
        {"h2: hpack static and literal", test_h2_hpack},
        {"h2: hpack dynamic table", test_h2_hpack_dynamic},
#if defined(JANUS_TLS)
        {"tls: handshake and echo", test_tls_handshake},
#endif
    };

    {
        int result = janus_test_run(tests, sizeof(tests) / sizeof(tests[0]));

        janus_http_proxy_shutdown();
        return result;
    }
}
