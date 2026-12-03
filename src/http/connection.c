#include "janus/http/connection.h"

#include <errno.h>
#include <string.h>

#include "janus/http/body.h"
#include "janus/http/method.h"
#include "janus/http/parser.h"
#include "janus/http/proxy.h"
#include "janus/http/response.h"
#include "janus/http/status.h"
#include "janus/server/metrics.h"

enum janus_http_conn_read_result {
    JANUS_HTTP_CONN_READ_DATA = 0,
    JANUS_HTTP_CONN_READ_EOF,
    JANUS_HTTP_CONN_READ_TIMEOUT,
    JANUS_HTTP_CONN_READ_ERROR,
};

typedef struct janus_http_connection {
    const janus_server_config_t *server;
    const janus_router_t *router;
    janus_io_t *io;
    const char *peer;
    janus_logger_t *logger;
    janus_http_limits_t limits;
    janus_pool_t *pool;
    janus_http_parser_t parser;
    janus_buffer_t input;
    janus_buffer_t output;
    janus_buffer_t request_body;
} janus_http_connection_t;

static int janus_http_conn_collect_body(void *context, const unsigned char *data, size_t length) {
    janus_buffer_t *buffer = (janus_buffer_t *)context;

    if (data == NULL && length > 0) {
        return -1;
    }
    return janus_buffer_append(buffer, data, length) == 0 ? 0 : -1;
}

static int janus_http_conn_read(janus_http_connection_t *connection, janus_error_t *error) {
    unsigned char scratch[4096];
    size_t bytes_read = 0;
    int result = janus_io_read(connection->io, scratch, sizeof(scratch), &bytes_read);

    if (result == 0) {
        if (bytes_read == 0) {
            return JANUS_HTTP_CONN_READ_EOF;
        }
        if (janus_buffer_append(&connection->input, scratch, bytes_read) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering input");
            return JANUS_HTTP_CONN_READ_ERROR;
        }
        return JANUS_HTTP_CONN_READ_DATA;
    }
    if (result == -EAGAIN || result == -ETIMEDOUT) {
        return JANUS_HTTP_CONN_READ_TIMEOUT;
    }

    {
        char message[128];
        (void)janus_strerror(result, message, sizeof(message));
        JANUS_ERROR_SET(error, result, "read failed: %s", message);
    }
    return JANUS_HTTP_CONN_READ_ERROR;
}

static int janus_http_conn_flush(janus_http_connection_t *connection, janus_error_t *error) {
    const unsigned char *data = janus_buffer_const_data(&connection->output);
    size_t length = janus_buffer_length(&connection->output);
    size_t offset = 0;

    while (offset < length) {
        size_t written = 0;
        int result = janus_io_write(connection->io, data + offset, length - offset, &written);

        if (result == 0 && written > 0) {
            offset += written;
            continue;
        }
        if (result == -EAGAIN || result == -ETIMEDOUT) {
            JANUS_ERROR_SET(error, -ETIMEDOUT, "write timed out");
            return -1;
        }
        if (result != 0) {
            char message[128];
            (void)janus_strerror(result, message, sizeof(message));
            JANUS_ERROR_SET(error, result, "write failed: %s", message);
            return -1;
        }
        JANUS_ERROR_SET(error, -EIO, "write made no progress");
        return -1;
    }
    return 0;
}

static int janus_http_conn_send_error(janus_http_connection_t *connection, int status,
                                      enum janus_http_version version, bool keep_alive,
                                      bool head_only, janus_error_t *error) {
    int result;

    janus_buffer_clear(&connection->output);
    result = janus_http_build_error_response(&connection->output, status, version, keep_alive,
                                             head_only);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to build error response");
        return -1;
    }
    return janus_http_conn_flush(connection, error);
}

static int janus_http_conn_send_continue(janus_http_connection_t *connection,
                                         janus_error_t *error) {
    static const char response[] = "HTTP/1.1 100 Continue\r\n\r\n";

    janus_buffer_clear(&connection->output);
    if (janus_buffer_append(&connection->output, response, sizeof(response) - 1u) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory building 100-continue");
        return -1;
    }
    return janus_http_conn_flush(connection, error);
}

static int janus_http_conn_send_respond(janus_http_connection_t *connection,
                                        const janus_http_request_t *request,
                                        const janus_respond_config_t *respond,
                                        janus_error_t *error) {
    janus_http_response_t response;
    bool head_only = request->method == JANUS_HTTP_METHOD_HEAD;
    int result;

    janus_buffer_clear(&connection->output);

    result = janus_http_response_init(&response, &connection->output, connection->pool,
                                      request->version, request->keep_alive, head_only);
    if (result != 0) {
        JANUS_ERROR_SET(error, result, "failed to initialize response");
        return -1;
    }
    if (janus_http_response_set_status(&response, respond->status) != 0 ||
        janus_http_response_add_header(&response, "Content-Type", 12, "text/plain; charset=utf-8",
                                       25) != 0 ||
        janus_http_response_set_content_length(&response, respond->body_len) != 0 ||
        (request->request_id != NULL &&
         janus_http_response_add_header(&response, "X-Request-ID", 12, request->request_id,
                                        request->request_id_len) != 0) ||
        janus_http_response_send_headers(&response) != 0 ||
        janus_http_response_write(&response, respond->body, respond->body_len) != 0 ||
        janus_http_response_end(&response) != 0) {
        JANUS_ERROR_SET(error, -EIO, "failed to build response");
        return -1;
    }

    return janus_http_conn_flush(connection, error);
}

static int janus_http_conn_handle_request(janus_http_connection_t *connection,
                                          janus_error_t *error) {
    const janus_http_request_t *request;
    size_t consumed = 0;
    int parse_result;

    janus_buffer_clear(&connection->request_body);

    for (;;) {
        const char *data = (const char *)janus_buffer_const_data(&connection->input);
        size_t length = janus_buffer_length(&connection->input);

        parse_result = janus_http_parser_execute(&connection->parser, data, length, &consumed);
        janus_buffer_consume(&connection->input, consumed);

        if (parse_result == JANUS_HTTP_PARSE_HEADERS_DONE) {
            break;
        }
        if (parse_result == JANUS_HTTP_PARSE_ERROR) {
            int status = janus_http_parser_error_status(&connection->parser);

            if (status < 400) {
                status = 400;
            }
            if (connection->logger != NULL) {
                JANUS_LOG_WARN(connection->logger, "http", "protocol error: %s",
                               janus_http_parser_error(&connection->parser)->message);
            }
            (void)janus_http_conn_send_error(connection, status, JANUS_HTTP_VERSION_11, false,
                                             false, error);
            return 0;
        }

        {
            int read_result = janus_http_conn_read(connection, error);

            if (read_result == JANUS_HTTP_CONN_READ_EOF) {
                return 0;
            }
            if (read_result == JANUS_HTTP_CONN_READ_TIMEOUT) {
                (void)janus_http_conn_send_error(connection, 408, JANUS_HTTP_VERSION_11, false,
                                                 false, error);
                return 0;
            }
            if (read_result == JANUS_HTTP_CONN_READ_ERROR) {
                return -1;
            }
        }
    }

    request = janus_http_parser_request(&connection->parser);
    janus_http_request_assign_id((janus_http_request_t *)request);

    if (request->expect_continue && request->body_mode != JANUS_HTTP_BODY_NONE) {
        if (janus_http_conn_send_continue(connection, error) != 0) {
            return -1;
        }
    }

    if (request->body_mode != JANUS_HTTP_BODY_NONE) {
        janus_http_body_decoder_t decoder;
        int init_result =
            janus_http_body_decoder_init(&decoder, request->body_mode, request->content_length,
                                         &connection->limits, connection->pool);

        if (init_result != 0) {
            int status = janus_http_body_error_status(&decoder);

            janus_http_body_decoder_destroy(&decoder);
            if (status < 400) {
                status = 400;
            }
            (void)janus_http_conn_send_error(connection, status, request->version, false,
                                             request->method == JANUS_HTTP_METHOD_HEAD, error);
            return 0;
        }

        for (;;) {
            const unsigned char *data = janus_buffer_const_data(&connection->input);
            size_t length = janus_buffer_length(&connection->input);
            int body_result;

            if (length == 0) {
                int read_result = janus_http_conn_read(connection, error);

                if (read_result == JANUS_HTTP_CONN_READ_EOF) {
                    janus_http_body_decoder_destroy(&decoder);
                    return 0;
                }
                if (read_result == JANUS_HTTP_CONN_READ_TIMEOUT) {
                    (void)janus_http_conn_send_error(connection, 408, request->version, false,
                                                     request->method == JANUS_HTTP_METHOD_HEAD,
                                                     error);
                    janus_http_body_decoder_destroy(&decoder);
                    return 0;
                }
                if (read_result == JANUS_HTTP_CONN_READ_ERROR) {
                    janus_http_body_decoder_destroy(&decoder);
                    return -1;
                }
                continue;
            }

            body_result =
                janus_http_body_decode(&decoder, data, length, &consumed,
                                       janus_http_conn_collect_body, &connection->request_body);
            janus_buffer_consume(&connection->input, consumed);

            if (body_result == JANUS_HTTP_BODY_DONE) {
                break;
            }
            if (body_result == JANUS_HTTP_BODY_ERROR) {
                int status = janus_http_body_error_status(&decoder);

                if (status < 400) {
                    status = 400;
                }
                (void)janus_http_conn_send_error(connection, status, request->version, false,
                                                 request->method == JANUS_HTTP_METHOD_HEAD, error);
                janus_http_body_decoder_destroy(&decoder);
                return 0;
            }
            if (consumed == 0) {
                int read_result = janus_http_conn_read(connection, error);

                if (read_result == JANUS_HTTP_CONN_READ_EOF) {
                    janus_http_body_decoder_destroy(&decoder);
                    return 0;
                }
                if (read_result == JANUS_HTTP_CONN_READ_TIMEOUT) {
                    (void)janus_http_conn_send_error(connection, 408, request->version, false,
                                                     request->method == JANUS_HTTP_METHOD_HEAD,
                                                     error);
                    janus_http_body_decoder_destroy(&decoder);
                    return 0;
                }
                if (read_result == JANUS_HTTP_CONN_READ_ERROR) {
                    janus_http_body_decoder_destroy(&decoder);
                    return -1;
                }
            }
        }

        janus_http_body_decoder_destroy(&decoder);
    }

    {
        size_t route_index = 0;
        int match_result = janus_router_match(connection->router, request, &route_index);
        bool keep_alive = request->keep_alive;
        bool head_only = request->method == JANUS_HTTP_METHOD_HEAD;
        int status = 200;

        if (match_result != 0) {
            status = 404;
            if (janus_http_conn_send_error(connection, status, request->version, keep_alive,
                                           head_only, error) != 0) {
                return -1;
            }
        } else {
            const janus_route_config_t *route = janus_router_route(connection->router, route_index);
            const janus_handler_config_t *handler =
                route != NULL && route->handler_count > 0 ? &route->handlers[0] : NULL;

            if (handler == NULL) {
                status = 500;
                if (janus_http_conn_send_error(connection, status, request->version, keep_alive,
                                               head_only, error) != 0) {
                    return -1;
                }
            } else if (handler->type == JANUS_HANDLER_RESPOND) {
                status = handler->as.respond.status;
                if (janus_http_conn_send_respond(connection, request, &handler->as.respond,
                                                 error) != 0) {
                    return -1;
                }
            } else if (handler->type == JANUS_HANDLER_REVERSE_PROXY) {
                int proxy_status = 0;
                bool proxy_keep_alive = false;
                bool proxy_started = false;

                if (request->upgrade_requested) {
                    status = 501;
                    keep_alive = false;
                    if (janus_http_conn_send_error(connection, status, request->version, false,
                                                   head_only, error) != 0) {
                        return -1;
                    }
                } else {
                    int proxy_result = janus_http_proxy_request(
                        &handler->as.reverse_proxy, request,
                        janus_buffer_const_data(&connection->request_body),
                        janus_buffer_length(&connection->request_body), connection->peer,
                        connection->io, connection->pool, &connection->output, connection->logger,
                        &proxy_status, &proxy_keep_alive, &proxy_started, error);

                    if (proxy_result != 0) {
                        keep_alive = false;
                        janus_metrics_record_upstream_error();
                        if (proxy_started) {
                            status = 502;
                            if (connection->logger != NULL) {
                                JANUS_LOG_WARN(connection->logger, "proxy",
                                               "upstream failed after response started: %s",
                                               error->message);
                            }
                        } else {
                            int error_status =
                                proxy_result == -ETIMEDOUT
                                    ? 504
                                    : (proxy_result == -ENOTSUP
                                           ? 501
                                           : (proxy_result == -EHOSTUNREACH ? 503 : 502));

                            status = error_status;
                            if (connection->logger != NULL) {
                                JANUS_LOG_WARN(connection->logger, "proxy", "upstream failure: %s",
                                               error->message);
                            }
                            if (janus_http_conn_send_error(connection, status, request->version,
                                                           false, head_only, error) != 0) {
                                return -1;
                            }
                        }
                    } else {
                        status = proxy_status;
                        keep_alive = proxy_keep_alive;
                    }
                }
            } else {
                status = 500;
                if (janus_http_conn_send_error(connection, status, request->version, keep_alive,
                                               head_only, error) != 0) {
                    return -1;
                }
            }
        }

        if (connection->logger != NULL) {
            JANUS_LOG_INFO(
                connection->logger, "http", "%s \"%.*s %.*s\" %d",
                connection->peer != NULL ? connection->peer : "-", (int)request->method_len,
                request->method_name != NULL ? request->method_name : "", (int)request->target_len,
                request->target != NULL ? request->target : "", status);
        }

        janus_metrics_record_request(status);
        return keep_alive ? 1 : 0;
    }
}

int janus_http_connection_serve_prefix(const janus_server_config_t *server,
                                       const janus_router_t *router, janus_io_t *io,
                                       const char *peer, janus_logger_t *logger,
                                       const janus_http_limits_t *limits,
                                       const unsigned char *prefix, size_t prefix_length,
                                       janus_error_t *error) {
    janus_http_connection_t connection;
    janus_error_t local_error;
    int result = 0;

    if (error == NULL) {
        error = &local_error;
    }
    janus_error_clear(error);

    if (server == NULL || router == NULL || io == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid connection arguments");
        return -EINVAL;
    }

    memset(&connection, 0, sizeof(connection));
    connection.server = server;
    connection.router = router;
    connection.io = io;
    connection.peer = peer;
    connection.logger = logger;

    if (limits == NULL) {
        janus_http_limits_defaults(&connection.limits);
    } else {
        connection.limits = *limits;
    }

    connection.pool = janus_pool_create(0);
    if (connection.pool == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating connection pool");
        return -ENOMEM;
    }
    if (janus_http_parser_init(&connection.parser, connection.pool, &connection.limits) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating HTTP parser");
        janus_pool_destroy(connection.pool);
        return -ENOMEM;
    }
    if (janus_buffer_init(&connection.input, 4096) != 0 ||
        janus_buffer_init(&connection.output, 4096) != 0 ||
        janus_buffer_init(&connection.request_body, 4096) != 0) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating connection buffers");
        janus_buffer_free(&connection.request_body);
        janus_buffer_free(&connection.output);
        janus_buffer_free(&connection.input);
        janus_http_parser_destroy(&connection.parser);
        janus_pool_destroy(connection.pool);
        return -ENOMEM;
    }

    if (prefix_length != 0) {
        if (prefix == NULL || janus_buffer_append(&connection.input, prefix, prefix_length) != 0) {
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory buffering connection prefix");
            janus_buffer_free(&connection.request_body);
            janus_buffer_free(&connection.output);
            janus_buffer_free(&connection.input);
            janus_http_parser_destroy(&connection.parser);
            janus_pool_destroy(connection.pool);
            return -ENOMEM;
        }
    }

    for (;;) {
        int keep_alive = janus_http_conn_handle_request(&connection, error);

        if (keep_alive <= 0) {
            result = keep_alive == 0 ? 0 : -1;
            break;
        }

        janus_pool_reset(connection.pool);
        janus_http_parser_reset(&connection.parser);
        janus_buffer_clear(&connection.output);
    }

    janus_buffer_free(&connection.request_body);
    janus_buffer_free(&connection.output);
    janus_buffer_free(&connection.input);
    janus_http_parser_destroy(&connection.parser);
    janus_pool_destroy(connection.pool);
    return result;
}
int janus_http_connection_serve(const janus_server_config_t *server, const janus_router_t *router,
                                janus_io_t *io, const char *peer, janus_logger_t *logger,
                                const janus_http_limits_t *limits, janus_error_t *error) {
    return janus_http_connection_serve_prefix(server, router, io, peer, logger, limits, NULL, 0,
                                              error);
}
