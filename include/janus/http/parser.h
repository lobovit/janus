/*
 * parser.h - Incremental HTTP/1.x request-line and header parser.
 *
 * The parser is deliberately strict: no obs-fold, no bare CR or LF, no
 * whitespace before the colon, duplicate Host/Content-Length/Transfer-Encoding
 * rejected, Content-Length plus Transfer-Encoding rejected, and only chunked
 * transfer coding accepted. It stops exactly at the end of the header block so
 * the caller can hand the remaining bytes to the body decoder.
 */
#ifndef JANUS_HTTP_PARSER_H
#define JANUS_HTTP_PARSER_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/core/buffer.h"
#include "janus/core/error.h"
#include "janus/core/mem_pool.h"
#include "janus/http/limits.h"
#include "janus/http/request.h"

enum janus_http_parse_result {
    JANUS_HTTP_PARSE_ERROR = -1,
    JANUS_HTTP_PARSE_NEED_MORE = 0,
    JANUS_HTTP_PARSE_HEADERS_DONE = 1,
};

typedef struct janus_http_parser {
    enum {
        JANUS_HTTP_PARSER_REQUEST_LINE = 0,
        JANUS_HTTP_PARSER_HEADERS,
        JANUS_HTTP_PARSER_DONE,
        JANUS_HTTP_PARSER_ERROR,
    } state;

    janus_http_limits_t limits;
    janus_pool_t *pool;
    janus_http_request_t request;
    janus_buffer_t line;

    size_t total_header_bytes;
    size_t header_count;
    bool pending_cr;

    bool has_host_header;
    bool has_content_length;
    bool has_transfer_encoding;
    bool has_upgrade_value;
    bool connection_close;
    bool connection_keep_alive;
    bool connection_upgrade;

    int error_status;
    janus_error_t error;
} janus_http_parser_t;

int janus_http_parser_init(janus_http_parser_t *parser, janus_pool_t *pool,
                           const janus_http_limits_t *limits);
void janus_http_parser_destroy(janus_http_parser_t *parser);

/**
 * janus_http_parser_reset - Prepare for the next request on the connection.
 * @parser: parser.
 *
 * The caller must reset the pool before or after this call; the parser only
 * resets its own state and the request structure.
 */
void janus_http_parser_reset(janus_http_parser_t *parser);

/**
 * janus_http_parser_execute - Feed bytes into the parser.
 * @parser: parser.
 * @data: input bytes.
 * @length: input length.
 * @consumed: receives the number of bytes consumed.
 *
 * Return: HEADERS_DONE when the header block is complete, NEED_MORE when more
 * input is required, ERROR on a protocol failure. On success @consumed points
 * just past the terminating CRLF.
 */
int janus_http_parser_execute(janus_http_parser_t *parser, const char *data, size_t length,
                              size_t *consumed);

const janus_http_request_t *janus_http_parser_request(const janus_http_parser_t *parser);
int janus_http_parser_error_status(const janus_http_parser_t *parser);
const janus_error_t *janus_http_parser_error(const janus_http_parser_t *parser);

#endif /* JANUS_HTTP_PARSER_H */
