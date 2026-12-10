#ifndef JANUS_TESTS_TESTS_H
#define JANUS_TESTS_TESTS_H

int test_error_set_clear(void);
int test_error_strerror(void);
int test_cli_parse(void);

int test_mem_pool_basic(void);
int test_mem_pool_large(void);
int test_mem_pool_calloc_overflow(void);
int test_mem_pool_memalign(void);
int test_mem_pool_reset(void);

int test_buffer_append(void);
int test_buffer_consume(void);
int test_buffer_alias(void);
int test_buffer_overflow(void);

int test_net_listen_connect(void);
int test_poll_read_write(void);
int test_net_connect_finish(void);
int test_dns_cache(void);
int test_thread_mutex(void);

int test_deadline_basic(void);

int test_http_headers_basic(void);
int test_http_headers_validation(void);
int test_http_headers_tokens(void);

int test_http_uri_origin(void);
int test_http_uri_errors(void);
int test_http_uri_absolute(void);
int test_http_uri_limits_and_merge(void);
int test_http_validate_host(void);

int test_http_parser_basic(void);
int test_http_parser_incremental(void);
int test_http_parser_framing(void);
int test_http_parser_absolute_connect_upgrade(void);
int test_http_parser_errors(void);
int test_http_parser_limits(void);

int test_http_body_fixed(void);
int test_http_body_chunked(void);
int test_http_body_errors(void);
int test_http_body_trailers(void);
int test_http_body_pipeline(void);

int test_http_response_content_length(void);
int test_http_response_chunked(void);
int test_http_response_head_and_204(void);
int test_http_response_errors(void);
int test_http_response_error_page(void);

int test_http_hostile_table(void);
int test_http_hostile_nul(void);

int test_json_parse_basic(void);
int test_json_errors(void);
int test_json_unicode(void);
int test_json_write(void);

int test_config_valid(void);
int test_config_respond_and_json(void);
int test_config_errors(void);
int test_config_tls_client_auth_modes(void);
int test_config_file(void);

int test_caddyfile_basic(void);
int test_caddyfile_path_and_defaults(void);
int test_caddyfile_errors(void);

int test_router_matching(void);
int test_router_wildcards_and_or(void);
int test_router_no_routes(void);

int test_connection_respond(void);
int test_connection_keep_alive(void);
int test_connection_body_and_errors(void);
int test_connection_reverse_proxy_failure(void);
int test_connection_reverse_proxy_success(void);
int test_connection_reverse_proxy_early_hints(void);
int test_connection_reverse_proxy_chunked(void);
int test_connection_reverse_proxy_keep_alive(void);
int test_connection_reverse_proxy_pool(void);
int test_connection_reverse_proxy_retry(void);
int test_connection_reverse_proxy_health(void);
int test_metrics_render(void);
int test_h2_frame_header(void);
int test_h2_hpack(void);
int test_h2_hpack_dynamic(void);
int test_h2_hpack_rfc7541(void);
int test_h2_hpack_limits(void);
int test_h2_hpack_encode_context(void);
int test_h2_settings(void);
int test_h2_preface_and_frames(void);
int test_h2_error_frames(void);
int test_h2_connection_settings(void);
int test_h2_connection_errors(void);
int test_h2_connection_dispatch(void);
int test_h2_connection_headers_after_end_stream(void);
int test_h2_connection_goaway_on_error(void);
int test_h2_connection_stream_continuation(void);
int test_h2_connection_refused_stream_limit(void);
int test_h2_connection_flow_control(void);
int test_h2_connection_stream_lifecycle(void);
int test_h2_connection_initial_window_update(void);
int test_h2_request_from_headers(void);
int test_h2_request_rejects_invalid_headers(void);
int test_h2_request_pseudo_header_rules(void);
int test_h2_response_headers_and_data(void);
int test_h2_response_continuation_and_trailers(void);
int test_h2_response_flow_control(void);
int test_h2_response_field_validation(void);
int test_h2_dispatch_respond(void);
int test_h2_dispatch_content_length_overrun(void);
int test_h2_serve_respond(void);
int test_h2_serve_settings_timeout(void);
int test_h2_serve_idle_timeout(void);
int test_h2_client_request(void);
int test_h2_client_interim_headers(void);
int test_connection_proxy_h2(void);
int test_connection_proxy_async(void);
int test_connection_proxy_h2c(void);
int test_connection_proxy_h2c_async(void);

#if defined(JANUS_TLS)
int test_tls_handshake(void);
int test_tls_async_proxy(void);
#endif

#endif /* JANUS_TESTS_TESTS_H */
