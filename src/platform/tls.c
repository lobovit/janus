#include "janus/platform/tls.h"

#include <errno.h>
#include <limits.h>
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
};

struct janus_tls_client_context {
    SSL_CTX *ctx;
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

void janus_tls_context_destroy(janus_tls_context_t *context) {
    if (context == NULL) {
        return;
    }
    SSL_CTX_free(context->ctx);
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

void janus_tls_client_context_destroy(janus_tls_client_context_t *context) {
    if (context == NULL) {
        return;
    }
    SSL_CTX_free(context->ctx);
    free(context);
}

int janus_tls_client_connect(janus_tls_client_context_t *context, janus_socket_t fd,
                             const char *server_name, janus_tls_connection_t **out,
                             janus_error_t *error) {
    janus_tls_connection_t *connection;
    int result;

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

    result = SSL_connect(connection->ssl);
    if (result != 1) {
        int code =
            janus_tls_status_error(connection->ssl, result, error, "TLS client handshake failed");

        SSL_free(connection->ssl);
        free(connection);
        return code;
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
