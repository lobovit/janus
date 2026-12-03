#include "janus_test.h"
#include "tests.h"

#include <errno.h>
#include <string.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/mem_pool.h"
#include "janus/http/h2.h"
#include "janus/http/h2_conn.h"
#include "janus/http/h2_dispatch.h"
#include "janus/http/router.h"

int test_h2_dispatch_respond(void) {
    janus_h2_header_field_t request_fields[] = {
        {":method", 7, "GET", 3},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},
    };
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    const char *paths[] = {"/"};
    const char *body = "ok";
    janus_match_set_t match;
    janus_respond_config_t respond;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_pool_t *config_pool = NULL;
    janus_router_t *router = NULL;
    janus_h2_dispatch_t *dispatch = NULL;
    janus_h2_hpack_context_t *request_encoder = NULL;
    janus_h2_hpack_context_t *response_decoder = NULL;
    janus_h2_connection_t connection;
    janus_buffer_t request_block;
    janus_buffer_t request_frame;
    janus_buffer_t output;
    janus_h2_frame_header_t frame_header;
    janus_h2_header_field_t decoded[8];
    janus_error_t error;
    unsigned char encoded_header[9];
    size_t count = 0;
    size_t consumed = 0;
    size_t offset = 0;

    memset(&match, 0, sizeof(match));
    match.paths = paths;
    match.path_count = 1;
    memset(&respond, 0, sizeof(respond));
    respond.status = 200;
    respond.body = body;
    respond.body_len = 2;
    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_RESPOND;
    handler.as.respond = respond;
    memset(&route, 0, sizeof(route));
    route.matches = &match;
    route.match_count = 1;
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    JT_ASSERT_EQ_I64(janus_buffer_init(&request_block, 64), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&request_frame, 128), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 256), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&request_encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&response_decoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(
                         request_encoder, request_fields,
                         sizeof(request_fields) / sizeof(request_fields[0]), &request_block),
                     0);
    frame_header.length = (uint32_t)janus_buffer_length(&request_block);
    frame_header.type = JANUS_H2_FRAME_HEADERS;
    frame_header.flags = JANUS_H2_FLAG_END_HEADERS | JANUS_H2_FLAG_END_STREAM;
    frame_header.stream_id = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_header_encode(&frame_header, encoded_header), 0);
    JT_ASSERT_EQ_I64(janus_buffer_append(&request_frame, encoded_header, sizeof(encoded_header)),
                     0);
    JT_ASSERT_EQ_I64(janus_buffer_append(&request_frame, janus_buffer_const_data(&request_block),
                                         janus_buffer_length(&request_block)),
                     0);

    config_pool = janus_pool_create(0);
    JT_ASSERT(config_pool != NULL);
    router = janus_router_create(config_pool, &server, &error);
    JT_ASSERT(router != NULL);
    JT_ASSERT_EQ_I64(janus_h2_connection_init(&connection, NULL), 0);
    dispatch = janus_h2_dispatch_create(router, &connection, NULL, 65536, 16384, &error);
    JT_ASSERT(dispatch != NULL);
    janus_h2_connection_set_stream_handler(&connection, janus_h2_dispatch_frame, dispatch);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    janus_buffer_clear(&output);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, janus_buffer_const_data(&request_frame),
                                              janus_buffer_length(&request_frame), &output, &error),
                     0);

    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output),
                                                 janus_buffer_length(&output), 16384,
                                                 &frame_header),
                     0);
    JT_ASSERT_EQ_I64(frame_header.type, JANUS_H2_FRAME_HEADERS);
    JT_ASSERT_EQ_U64(frame_header.stream_id, 1);
    JT_ASSERT_EQ_I64(
        janus_h2_hpack_decode_context(response_decoder, janus_buffer_const_data(&output) + 9u,
                                      frame_header.length, decoded, 8, &count, &consumed, 65536),
        0);
    JT_ASSERT_EQ_U64(count, 4);
    JT_ASSERT_EQ_U64(decoded[0].name_len, 7);
    JT_ASSERT(memcmp(decoded[0].name, ":status", 7) == 0);
    JT_ASSERT_EQ_U64(decoded[0].value_len, 3);
    JT_ASSERT(memcmp(decoded[0].value, "200", 3) == 0);
    JT_ASSERT_EQ_U64(decoded[3].name_len, 12);
    JT_ASSERT(memcmp(decoded[3].name, "x-request-id", 12) == 0);
    offset = 9u + frame_header.length;
    JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(janus_buffer_const_data(&output) + offset,
                                                 janus_buffer_length(&output) - offset, 16384,
                                                 &frame_header),
                     0);
    JT_ASSERT_EQ_I64(frame_header.type, JANUS_H2_FRAME_DATA);
    JT_ASSERT_EQ_U64(frame_header.flags, JANUS_H2_FLAG_END_STREAM);
    JT_ASSERT_EQ_U64(frame_header.length, 2);
    JT_ASSERT(memcmp(janus_buffer_const_data(&output) + offset + 9u, "ok", 2) == 0);

    janus_h2_connection_destroy(&connection);
    janus_h2_dispatch_destroy(dispatch);
    janus_router_destroy(router);
    janus_pool_destroy(config_pool);
    janus_h2_hpack_context_destroy(response_decoder);
    janus_h2_hpack_context_destroy(request_encoder);
    janus_buffer_free(&output);
    janus_buffer_free(&request_frame);
    janus_buffer_free(&request_block);
    return 0;
}

int test_h2_dispatch_content_length_overrun(void) {
    janus_h2_header_field_t request_fields[] = {
        {":method", 7, "POST", 4},
        {":scheme", 7, "https", 5},
        {":authority", 10, "example.com", 11},
        {":path", 5, "/", 1},
        {"content-length", 14, "2", 1},
    };
    static const unsigned char client_settings[] = {0x00, 0x00, 0x00, 0x04, 0x00,
                                                    0x00, 0x00, 0x00, 0x00};
    const char *paths[] = {"/"};
    janus_match_set_t match;
    janus_upstream_config_t upstream;
    janus_reverse_proxy_config_t proxy;
    janus_handler_config_t handler;
    janus_route_config_t route;
    janus_server_config_t server;
    janus_pool_t *config_pool = NULL;
    janus_router_t *router = NULL;
    janus_h2_dispatch_t *dispatch = NULL;
    janus_h2_hpack_context_t *request_encoder = NULL;
    janus_h2_hpack_context_t *response_decoder = NULL;
    janus_h2_connection_t connection;
    janus_buffer_t request_block;
    janus_buffer_t request_frame;
    janus_buffer_t output;
    janus_h2_frame_header_t frame_header;
    janus_h2_header_field_t decoded[8];
    janus_error_t error;
    unsigned char encoded_header[9];
    size_t count = 0;
    size_t consumed = 0;

    memset(&match, 0, sizeof(match));
    match.paths = paths;
    match.path_count = 1;
    memset(&upstream, 0, sizeof(upstream));
    upstream.address = "127.0.0.1:1";
    upstream.address_len = 11;
    upstream.host = "127.0.0.1";
    upstream.host_len = 9;
    upstream.port = 1;
    upstream.weight = 1;
    memset(&proxy, 0, sizeof(proxy));
    proxy.upstreams = &upstream;
    proxy.upstream_count = 1;
    proxy.lb_policy = JANUS_LB_ROUND_ROBIN;
    memset(&handler, 0, sizeof(handler));
    handler.type = JANUS_HANDLER_REVERSE_PROXY;
    handler.as.reverse_proxy = proxy;
    memset(&route, 0, sizeof(route));
    route.matches = &match;
    route.match_count = 1;
    route.handlers = &handler;
    route.handler_count = 1;
    memset(&server, 0, sizeof(server));
    server.routes = &route;
    server.route_count = 1;

    JT_ASSERT_EQ_I64(janus_buffer_init(&request_block, 64), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&request_frame, 128), 0);
    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 256), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&request_encoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_context_init(&response_decoder, 4096), 0);
    JT_ASSERT_EQ_I64(janus_h2_hpack_encode_context(
                         request_encoder, request_fields,
                         sizeof(request_fields) / sizeof(request_fields[0]), &request_block),
                     0);
    frame_header.length = (uint32_t)janus_buffer_length(&request_block);
    frame_header.type = JANUS_H2_FRAME_HEADERS;
    frame_header.flags = JANUS_H2_FLAG_END_HEADERS;
    frame_header.stream_id = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_header_encode(&frame_header, encoded_header), 0);
    JT_ASSERT_EQ_I64(janus_buffer_append(&request_frame, encoded_header, sizeof(encoded_header)),
                     0);
    JT_ASSERT_EQ_I64(janus_buffer_append(&request_frame, janus_buffer_const_data(&request_block),
                                         janus_buffer_length(&request_block)),
                     0);

    config_pool = janus_pool_create(0);
    JT_ASSERT(config_pool != NULL);
    router = janus_router_create(config_pool, &server, &error);
    JT_ASSERT(router != NULL);
    JT_ASSERT_EQ_I64(janus_h2_connection_init(&connection, NULL), 0);
    dispatch = janus_h2_dispatch_create(router, &connection, NULL, 65536, 16384, &error);
    JT_ASSERT(dispatch != NULL);
    janus_h2_connection_set_stream_handler(&connection, janus_h2_dispatch_frame, dispatch);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, (const unsigned char *)JANUS_H2_PREFACE,
                                              JANUS_H2_PREFACE_LEN, &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, client_settings, sizeof(client_settings),
                                              &output, &error),
                     0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, janus_buffer_const_data(&request_frame),
                                              janus_buffer_length(&request_frame), &output, &error),
                     0);
    janus_buffer_clear(&output);

    frame_header.length = 3;
    frame_header.type = JANUS_H2_FRAME_DATA;
    frame_header.flags = 0;
    frame_header.stream_id = 1;
    JT_ASSERT_EQ_I64(janus_h2_frame_header_encode(&frame_header, encoded_header), 0);
    JT_ASSERT_EQ_I64(janus_buffer_append(&request_frame, encoded_header, sizeof(encoded_header)),
                     0);
    JT_ASSERT_EQ_I64(janus_buffer_append(&request_frame, (const unsigned char *)"abc", 3), 0);
    JT_ASSERT_EQ_I64(janus_h2_connection_feed(&connection, janus_buffer_const_data(&request_frame),
                                              janus_buffer_length(&request_frame), &output, &error),
                     0);

    {
        const unsigned char *data = janus_buffer_const_data(&output);
        size_t length = janus_buffer_length(&output);
        size_t frame_offset = 0;
        bool saw_status = false;

        while (frame_offset + 9u <= length) {
            JT_ASSERT_EQ_I64(janus_h2_frame_header_parse(data + frame_offset, length - frame_offset,
                                                         16384, &frame_header),
                             0);
            if (frame_header.type == JANUS_H2_FRAME_HEADERS) {
                JT_ASSERT_EQ_I64(janus_h2_hpack_decode_context(
                                     response_decoder, data + frame_offset + 9u,
                                     frame_header.length, decoded, 8, &count, &consumed, 65536),
                                 0);
                if (count != 0 && decoded[0].name_len == 7 &&
                    memcmp(decoded[0].name, ":status", 7) == 0 && decoded[0].value_len == 3 &&
                    memcmp(decoded[0].value, "400", 3) == 0) {
                    saw_status = true;
                }
            }
            frame_offset += (size_t)frame_header.length + 9u;
        }
        JT_ASSERT(saw_status);
    }

    janus_h2_connection_destroy(&connection);
    janus_h2_dispatch_destroy(dispatch);
    janus_router_destroy(router);
    janus_pool_destroy(config_pool);
    janus_h2_hpack_context_destroy(response_decoder);
    janus_h2_hpack_context_destroy(request_encoder);
    janus_buffer_free(&output);
    janus_buffer_free(&request_frame);
    janus_buffer_free(&request_block);
    return 0;
}
