#include "janus/platform/tls.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"
#endif
#include <openssl/err.h>
#include <openssl/ssl.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

struct janus_tls_context {
    SSL_CTX *ctx;
    unsigned char *alpn;
    size_t alpn_len;
};

struct janus_tls_client_context {
    SSL_CTX *ctx;
    unsigned char *alpn;
    size_t alpn_len;
};

struct janus_tls_connection {
    SSL *ssl;
};

static void janus_tls_set_ssl_error(janus_error_t *error, int code, const char *prefix) {
    unsigned long detail = ERR_get_error();
    char text[192];

    if (detail != 0) {
        ERR_error_string_n(detail, text, sizeof(text));
    } else {
        (void)snprintf(text, sizeof(text), "TLS operation failed");
    }
    JANUS_ERROR_SET(error, code, "%s: %s", prefix, text);
}

static int janus_tls_status_error(SSL *ssl, int result, janus_error_t *error, const char *prefix) {
    int ssl_error = SSL_get_error(ssl, result);

    switch (ssl_error) {
        case SSL_ERROR_WANT_READ:
        case SSL_ERROR_WANT_WRITE:
            return -EAGAIN;
        case SSL_ERROR_SYSCALL: {
            int code = janus_net_last_error();

            JANUS_ERROR_SET(error, code, "%s: %s", prefix,
                            code == -EIO ? "socket failure" : "socket I/O failed");
            return code;
        }
        case SSL_ERROR_ZERO_RETURN:
            JANUS_ERROR_SET(error, -ECONNRESET, "%s: peer closed TLS session", prefix);
            return -ECONNRESET;
        default:
            janus_tls_set_ssl_error(error, -EIO, prefix);
            return -EIO;
    }
}

static int janus_tls_alpn_wire(const char *const *protocols, size_t count, unsigned char **out,
                               size_t *out_len, janus_error_t *error) {
    unsigned char *wire;
    size_t total = 0;
    size_t index;
    size_t offset = 0;

    if ((count != 0 && protocols == NULL) || out == NULL || out_len == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid ALPN protocol list");
        return -EINVAL;
    }
    *out = NULL;
    *out_len = 0;
    for (index = 0; index < count; index++) {
        size_t length;

        if (protocols[index] == NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid ALPN protocol");
            return -EINVAL;
        }
        length = strlen(protocols[index]);
        if (length == 0 || length > 255 || total > SIZE_MAX - length - 1u) {
            JANUS_ERROR_SET(error, -EINVAL, "invalid ALPN protocol length");
            return -EINVAL;
        }
        total += length + 1u;
    }
    if (total == 0) {
        return 0;
    }
    wire = (unsigned char *)malloc(total);
    if (wire == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory encoding ALPN protocols");
        return -ENOMEM;
    }
    for (index = 0; index < count; index++) {
        size_t length = strlen(protocols[index]);

        wire[offset++] = (unsigned char)length;
        memcpy(wire + offset, protocols[index], length);
        offset += length;
    }
    *out = wire;
    *out_len = total;
    return 0;
}

static int janus_tls_alpn_select(SSL *ssl, const unsigned char **out, unsigned char *outlen,
                                 const unsigned char *in, unsigned int inlen, void *argument) {
    janus_tls_context_t *context = (janus_tls_context_t *)argument;
    unsigned char *selected = NULL;
    int result;

    (void)ssl;
    if (context == NULL || context->alpn == NULL || context->alpn_len == 0) {
        return SSL_TLSEXT_ERR_NOACK;
    }
    result = SSL_select_next_proto(&selected, outlen, context->alpn,
                                   (unsigned int)context->alpn_len, in, inlen);
    if (result != OPENSSL_NPN_NEGOTIATED) {
        return SSL_TLSEXT_ERR_NOACK;
    }
    *out = selected;
    return SSL_TLSEXT_ERR_OK;
}

int janus_tls_context_create(const char *cert_path, const char *key_path, janus_tls_context_t **out,
                             janus_error_t *error) {
    janus_tls_context_t *context;

    if (cert_path == NULL || key_path == NULL || out == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS context arguments");
        return -EINVAL;
    }
    *out = NULL;

    context = (janus_tls_context_t *)calloc(1, sizeof(*context));
    if (context == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating TLS context");
        return -ENOMEM;
    }

    ERR_clear_error();
    context->ctx = SSL_CTX_new(TLS_server_method());
    if (context->ctx == NULL) {
        janus_tls_set_ssl_error(error, -EIO, "failed to create TLS context");
        free(context);
        return -EIO;
    }

    (void)SSL_CTX_set_min_proto_version(context->ctx, TLS1_2_VERSION);
    (void)SSL_CTX_set_session_cache_mode(context->ctx, SSL_SESS_CACHE_OFF);
    (void)SSL_CTX_set_mode(context->ctx, SSL_MODE_RELEASE_BUFFERS);
    (void)SSL_CTX_set_options(context->ctx,
                              SSL_OP_NO_COMPRESSION | SSL_OP_CIPHER_SERVER_PREFERENCE);

    if (SSL_CTX_use_certificate_chain_file(context->ctx, cert_path) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS certificate");
        SSL_CTX_free(context->ctx);
        free(context);
        return -EINVAL;
    }
    if (SSL_CTX_use_PrivateKey_file(context->ctx, key_path, SSL_FILETYPE_PEM) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS private key");
        SSL_CTX_free(context->ctx);
        free(context);
        return -EINVAL;
    }
    if (SSL_CTX_check_private_key(context->ctx) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "TLS certificate and key do not match");
        SSL_CTX_free(context->ctx);
        free(context);
        return -EINVAL;
    }

    *out = context;
    return 0;
}

int janus_tls_context_set_alpn(janus_tls_context_t *context, const char *const *protocols,
                               size_t count, janus_error_t *error) {
    unsigned char *wire = NULL;
    size_t wire_len = 0;
    int result;

    if (context == NULL || context->ctx == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS context");
        return -EINVAL;
    }
    result = janus_tls_alpn_wire(protocols, count, &wire, &wire_len, error);
    if (result != 0) {
        return result;
    }
    free(context->alpn);
    context->alpn = wire;
    context->alpn_len = wire_len;
    if (wire == NULL) {
        SSL_CTX_set_alpn_select_cb(context->ctx, NULL, NULL);
    } else {
        SSL_CTX_set_alpn_select_cb(context->ctx, janus_tls_alpn_select, context);
    }
    return 0;
}

void janus_tls_context_destroy(janus_tls_context_t *context) {
    if (context == NULL) {
        return;
    }
    SSL_CTX_free(context->ctx);
    free(context->alpn);
    free(context);
}

int janus_tls_accept(janus_tls_context_t *context, janus_socket_t fd, janus_tls_connection_t **out,
                     janus_error_t *error) {
    janus_tls_connection_t *connection;
    int result;

    if (context == NULL || context->ctx == NULL || out == NULL || !janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS accept arguments");
        return -EINVAL;
    }
    *out = NULL;

    connection = (janus_tls_connection_t *)calloc(1, sizeof(*connection));
    if (connection == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating TLS connection");
        return -ENOMEM;
    }

    ERR_clear_error();
    connection->ssl = SSL_new(context->ctx);
    if (connection->ssl == NULL) {
        janus_tls_set_ssl_error(error, -EIO, "failed to create TLS session");
        free(connection);
        return -EIO;
    }
    (void)SSL_set_mode(connection->ssl, SSL_MODE_AUTO_RETRY);
    if (SSL_set_fd(connection->ssl, (int)fd) != 1) {
        janus_tls_set_ssl_error(error, -EIO, "failed to attach TLS session to socket");
        SSL_free(connection->ssl);
        free(connection);
        return -EIO;
    }

    result = SSL_accept(connection->ssl);
    if (result != 1) {
        int code = janus_tls_status_error(connection->ssl, result, error, "TLS handshake failed");

        SSL_free(connection->ssl);
        free(connection);
        return code;
    }

    *out = connection;
    return 0;
}

int janus_tls_accept_start(janus_tls_context_t *context, janus_socket_t fd,
                           janus_tls_connection_t **out, janus_error_t *error) {
    janus_tls_connection_t *connection;

    if (context == NULL || context->ctx == NULL || out == NULL || !janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS accept arguments");
        return -EINVAL;
    }
    *out = NULL;
    connection = (janus_tls_connection_t *)calloc(1, sizeof(*connection));
    if (connection == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating TLS connection");
        return -ENOMEM;
    }
    ERR_clear_error();
    connection->ssl = SSL_new(context->ctx);
    if (connection->ssl == NULL) {
        janus_tls_set_ssl_error(error, -EIO, "failed to create TLS session");
        free(connection);
        return -EIO;
    }
    (void)SSL_set_mode(connection->ssl, SSL_MODE_AUTO_RETRY);
    if (SSL_set_fd(connection->ssl, (int)fd) != 1) {
        janus_tls_set_ssl_error(error, -EIO, "failed to attach TLS session to socket");
        SSL_free(connection->ssl);
        free(connection);
        return -EIO;
    }
    SSL_set_accept_state(connection->ssl);
    *out = connection;
    return 0;
}

int janus_tls_accept_handshake(janus_tls_connection_t *connection, bool *done, bool *want_write,
                               janus_error_t *error) {
    int result;

    if (connection == NULL || connection->ssl == NULL || done == NULL || want_write == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS handshake arguments");
        return -EINVAL;
    }
    *done = false;
    *want_write = false;
    ERR_clear_error();
    result = SSL_do_handshake(connection->ssl);
    if (result == 1) {
        *done = true;
        return 0;
    }
    switch (SSL_get_error(connection->ssl, result)) {
        case SSL_ERROR_WANT_READ:
            return 0;
        case SSL_ERROR_WANT_WRITE:
            *want_write = true;
            return 0;
        default:
            return janus_tls_status_error(connection->ssl, result, error, "TLS handshake failed");
    }
}

int janus_tls_client_context_create(bool verify, janus_tls_client_context_t **out,
                                    janus_error_t *error) {
    janus_tls_client_context_t *context;

    if (out == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS client context arguments");
        return -EINVAL;
    }
    *out = NULL;

    context = (janus_tls_client_context_t *)calloc(1, sizeof(*context));
    if (context == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating TLS client context");
        return -ENOMEM;
    }

    ERR_clear_error();
    context->ctx = SSL_CTX_new(TLS_client_method());
    if (context->ctx == NULL) {
        janus_tls_set_ssl_error(error, -EIO, "failed to create TLS client context");
        free(context);
        return -EIO;
    }
    (void)SSL_CTX_set_min_proto_version(context->ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(context->ctx, verify ? SSL_VERIFY_PEER : SSL_VERIFY_NONE, NULL);
    if (verify && SSL_CTX_set_default_verify_paths(context->ctx) != 1) {
        janus_tls_set_ssl_error(error, -EIO, "failed to load default CA paths");
        SSL_CTX_free(context->ctx);
        free(context);
        return -EIO;
    }

    *out = context;
    return 0;
}

int janus_tls_client_context_set_alpn(janus_tls_client_context_t *context,
                                      const char *const *protocols, size_t count,
                                      janus_error_t *error) {
    unsigned char *wire = NULL;
    size_t wire_len = 0;
    int result;

    if (context == NULL || context->ctx == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS client context");
        return -EINVAL;
    }
    result = janus_tls_alpn_wire(protocols, count, &wire, &wire_len, error);
    if (result != 0) {
        return result;
    }
    free(context->alpn);
    context->alpn = wire;
    context->alpn_len = wire_len;
    if (wire != NULL && SSL_CTX_set_alpn_protos(context->ctx, wire, (unsigned int)wire_len) != 0) {
        janus_tls_set_ssl_error(error, -EIO, "failed to configure client ALPN");
        free(context->alpn);
        context->alpn = NULL;
        context->alpn_len = 0;
        return -EIO;
    }
    return 0;
}

void janus_tls_client_context_destroy(janus_tls_client_context_t *context) {
    if (context == NULL) {
        return;
    }
    SSL_CTX_free(context->ctx);
    free(context->alpn);
    free(context);
}

int janus_tls_client_start(janus_tls_client_context_t *context, janus_socket_t fd,
                           const char *server_name, janus_tls_connection_t **out,
                           janus_error_t *error) {
    janus_tls_connection_t *connection;

    if (context == NULL || context->ctx == NULL || out == NULL || !janus_net_is_valid(fd)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS client connect arguments");
        return -EINVAL;
    }
    *out = NULL;

    connection = (janus_tls_connection_t *)calloc(1, sizeof(*connection));
    if (connection == NULL) {
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating TLS client connection");
        return -ENOMEM;
    }

    ERR_clear_error();
    connection->ssl = SSL_new(context->ctx);
    if (connection->ssl == NULL) {
        janus_tls_set_ssl_error(error, -EIO, "failed to create TLS client session");
        free(connection);
        return -EIO;
    }
    (void)SSL_set_mode(connection->ssl, SSL_MODE_AUTO_RETRY);
    if (SSL_set_fd(connection->ssl, (int)fd) != 1) {
        janus_tls_set_ssl_error(error, -EIO, "failed to attach TLS client session to socket");
        SSL_free(connection->ssl);
        free(connection);
        return -EIO;
    }
    if (server_name != NULL) {
        if (SSL_set_tlsext_host_name(connection->ssl, server_name) != 1) {
            janus_tls_set_ssl_error(error, -EIO, "failed to set TLS SNI");
            SSL_free(connection->ssl);
            free(connection);
            return -EIO;
        }
        if (SSL_get_verify_mode(connection->ssl) != SSL_VERIFY_NONE &&
            X509_VERIFY_PARAM_set1_host(SSL_get0_param(connection->ssl), server_name, 0) != 1) {
            janus_tls_set_ssl_error(error, -EIO, "failed to set TLS hostname verification");
            SSL_free(connection->ssl);
            free(connection);
            return -EIO;
        }
    }

    *out = connection;
    return 0;
}

int janus_tls_client_handshake(janus_tls_connection_t *connection, bool *done, bool *want_write,
                               janus_error_t *error) {
    int result;

    if (connection == NULL || connection->ssl == NULL || done == NULL || want_write == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS handshake arguments");
        return -EINVAL;
    }
    *done = false;
    *want_write = false;
    ERR_clear_error();
    result = SSL_connect(connection->ssl);
    if (result == 1) {
        *done = true;
        return 0;
    }
    {
        int ssl_error = SSL_get_error(connection->ssl, result);

        if (ssl_error == SSL_ERROR_WANT_READ) {
            return 0;
        }
        if (ssl_error == SSL_ERROR_WANT_WRITE) {
            *want_write = true;
            return 0;
        }
    }
    return janus_tls_status_error(connection->ssl, result, error, "TLS client handshake failed");
}

int janus_tls_client_connect(janus_tls_client_context_t *context, janus_socket_t fd,
                             const char *server_name, janus_tls_connection_t **out,
                             janus_error_t *error) {
    janus_tls_connection_t *connection = NULL;
    bool done = false;
    int result;

    result = janus_tls_client_start(context, fd, server_name, &connection, error);
    if (result != 0) {
        return result;
    }
    for (;;) {
        bool want_write = false;

        result = janus_tls_client_handshake(connection, &done, &want_write, error);
        if (result != 0) {
            janus_tls_connection_destroy(connection);
            return result;
        }
        if (done) {
            break;
        }
    }
    *out = connection;
    return 0;
}

void janus_tls_connection_destroy(janus_tls_connection_t *connection) {
    if (connection == NULL) {
        return;
    }
    if (connection->ssl != NULL) {
        (void)SSL_shutdown(connection->ssl);
        SSL_free(connection->ssl);
    }
    free(connection);
}

int janus_tls_connection_selected_alpn(janus_tls_connection_t *connection, const char **protocol,
                                       size_t *length) {
    const unsigned char *selected = NULL;
    unsigned int selected_len = 0;

    if (connection == NULL || connection->ssl == NULL || protocol == NULL || length == NULL) {
        return -EINVAL;
    }
    SSL_get0_alpn_selected(connection->ssl, &selected, &selected_len);
    if (selected == NULL || selected_len == 0) {
        return -ENOENT;
    }
    *protocol = (const char *)selected;
    *length = selected_len;
    return 0;
}

int janus_tls_connection_set_alpn(janus_tls_connection_t *connection, const char *const *protocols,
                                  size_t count, janus_error_t *error) {
    unsigned char *wire = NULL;
    size_t wire_len = 0;
    int result;

    if (connection == NULL || connection->ssl == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS ALPN connection");
        return -EINVAL;
    }
    result = janus_tls_alpn_wire(protocols, count, &wire, &wire_len, error);
    if (result != 0) {
        return result;
    }
    if (wire != NULL && SSL_set_alpn_protos(connection->ssl, wire, (unsigned int)wire_len) != 0) {
        janus_tls_set_ssl_error(error, -EIO, "failed to configure TLS ALPN");
        result = -EIO;
    }
    free(wire);
    return result;
}

int janus_tls_read(janus_tls_connection_t *connection, void *buffer, size_t length,
                   size_t *bytes_read) {
    int received;

    if (connection == NULL || connection->ssl == NULL || bytes_read == NULL) {
        return -EINVAL;
    }
    *bytes_read = 0;
    if (length == 0) {
        return 0;
    }
    if (buffer == NULL) {
        return -EINVAL;
    }
    if (length > (size_t)INT_MAX) {
        length = (size_t)INT_MAX;
    }

    ERR_clear_error();
    received = SSL_read(connection->ssl, buffer, (int)length);
    if (received > 0) {
        *bytes_read = (size_t)received;
        return 0;
    }
    if (received == 0) {
        int ssl_error = SSL_get_error(connection->ssl, received);

        if (ssl_error == SSL_ERROR_ZERO_RETURN) {
            return 0;
        }
        return janus_tls_status_error(connection->ssl, received, NULL, "TLS read failed");
    }
    return janus_tls_status_error(connection->ssl, received, NULL, "TLS read failed");
}

int janus_tls_write(janus_tls_connection_t *connection, const void *buffer, size_t length,
                    size_t *bytes_written) {
    int sent;

    if (connection == NULL || connection->ssl == NULL || bytes_written == NULL) {
        return -EINVAL;
    }
    *bytes_written = 0;
    if (length == 0) {
        return 0;
    }
    if (buffer == NULL) {
        return -EINVAL;
    }
    if (length > (size_t)INT_MAX) {
        length = (size_t)INT_MAX;
    }

    ERR_clear_error();
    sent = SSL_write(connection->ssl, buffer, (int)length);
    if (sent > 0) {
        *bytes_written = (size_t)sent;
        return 0;
    }
    return janus_tls_status_error(connection->ssl, sent, NULL, "TLS write failed");
}

int janus_tls_shutdown(janus_tls_connection_t *connection) {
    if (connection == NULL || connection->ssl == NULL) {
        return -EINVAL;
    }
    ERR_clear_error();
    (void)SSL_shutdown(connection->ssl);
    return 0;
}
