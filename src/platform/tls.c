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
#include <openssl/x509v3.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

typedef struct janus_tls_named_cert {
    SSL_CTX *ctx;
    char **names;
    size_t *name_lens;
    size_t name_count;
} janus_tls_named_cert_t;

struct janus_tls_context {
    SSL_CTX *ctx;
    unsigned char *alpn;
    size_t alpn_len;
    janus_tls_named_cert_t *certs;
    size_t cert_count;
    janus_tls_client_auth_t client_auth;
};

struct janus_tls_client_context {
    SSL_CTX *ctx;
    unsigned char *alpn;
    size_t alpn_len;
};

struct janus_tls_connection {
    SSL *ssl;
};

static int janus_tls_client_verify_cb(int preverify_ok, X509_STORE_CTX *store_ctx);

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

static void janus_tls_apply_defaults(SSL_CTX *ctx) {
    (void)SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    (void)SSL_CTX_set_session_cache_mode(ctx, SSL_SESS_CACHE_OFF);
    (void)SSL_CTX_set_mode(ctx, SSL_MODE_RELEASE_BUFFERS);
    (void)SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION | SSL_OP_CIPHER_SERVER_PREFERENCE);
}

static bool janus_tls_ascii_equal_ci(const char *left, const char *right, size_t length) {
    size_t index;

    for (index = 0; index < length; index++) {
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

static bool janus_tls_name_match(const char *pattern, size_t pattern_len, const char *name) {
    size_t name_len = strlen(name);

    if (pattern_len > 2u && pattern[0] == '*' && pattern[1] == '.') {
        const char *suffix = pattern + 1;
        size_t suffix_len = pattern_len - 1u;
        size_t label_len;
        size_t index;

        if (name_len <= suffix_len ||
            !janus_tls_ascii_equal_ci(name + name_len - suffix_len, suffix, suffix_len)) {
            return false;
        }
        label_len = name_len - suffix_len;
        for (index = 0; index < label_len; index++) {
            if (name[index] == '.') {
                return false;
            }
        }
        return true;
    }
    return name_len == pattern_len && janus_tls_ascii_equal_ci(pattern, name, pattern_len);
}

static int janus_tls_servername_cb(SSL *ssl, int *alert, void *argument) {
    janus_tls_context_t *context = (janus_tls_context_t *)argument;
    const char *name = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    size_t cert_index;
    size_t name_index;

    (void)alert;
    if (context == NULL || name == NULL || name[0] == '\0') {
        return SSL_TLSEXT_ERR_OK;
    }
    for (cert_index = 0; cert_index < context->cert_count; cert_index++) {
        janus_tls_named_cert_t *cert = &context->certs[cert_index];

        for (name_index = 0; name_index < cert->name_count; name_index++) {
            if (janus_tls_name_match(cert->names[name_index], cert->name_lens[name_index], name)) {
                if (SSL_set_SSL_CTX(ssl, cert->ctx) == NULL) {
                    return SSL_TLSEXT_ERR_ALERT_FATAL;
                }
                SSL_set_verify(ssl, SSL_CTX_get_verify_mode(cert->ctx), janus_tls_client_verify_cb);
                return SSL_TLSEXT_ERR_OK;
            }
        }
    }
    return SSL_TLSEXT_ERR_OK;
}

static void janus_tls_set_servername_cb(janus_tls_context_t *context, SSL_CTX *ctx) {
    SSL_CTX_set_tlsext_servername_callback(ctx, janus_tls_servername_cb);
    SSL_CTX_set_tlsext_servername_arg(ctx, context);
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

    janus_tls_apply_defaults(context->ctx);
    SSL_CTX_set_app_data(context->ctx, context);
    janus_tls_set_servername_cb(context, context->ctx);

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
    {
        size_t index;

        for (index = 0; index < context->cert_count; index++) {
            if (wire == NULL) {
                SSL_CTX_set_alpn_select_cb(context->certs[index].ctx, NULL, NULL);
            } else {
                SSL_CTX_set_alpn_select_cb(context->certs[index].ctx, janus_tls_alpn_select,
                                           context);
            }
        }
    }
    return 0;
}

int janus_tls_context_add_certificate(janus_tls_context_t *context, const char *cert_path,
                                      const char *key_path, const char *const *names,
                                      const size_t *name_lens, size_t name_count,
                                      janus_error_t *error) {
    SSL_CTX *ctx;
    janus_tls_named_cert_t *certs;
    janus_tls_named_cert_t *cert;
    char **name_copies = NULL;
    size_t *lengths = NULL;
    size_t index;

    if (context == NULL || context->ctx == NULL || cert_path == NULL || key_path == NULL ||
        names == NULL || name_lens == NULL || name_count == 0 || name_count > 256u) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS certificate arguments");
        return -EINVAL;
    }
    ctx = SSL_CTX_new(TLS_server_method());
    if (ctx == NULL) {
        janus_tls_set_ssl_error(error, -EIO, "failed to create TLS certificate context");
        return -EIO;
    }
    janus_tls_apply_defaults(ctx);
    SSL_CTX_set_app_data(ctx, context);
    janus_tls_set_servername_cb(context, ctx);
    if (SSL_CTX_use_certificate_chain_file(ctx, cert_path) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS certificate");
        SSL_CTX_free(ctx);
        return -EINVAL;
    }
    if (SSL_CTX_use_PrivateKey_file(ctx, key_path, SSL_FILETYPE_PEM) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS private key");
        SSL_CTX_free(ctx);
        return -EINVAL;
    }
    if (SSL_CTX_check_private_key(ctx) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "TLS certificate and key do not match");
        SSL_CTX_free(ctx);
        return -EINVAL;
    }
    if (context->alpn != NULL) {
        SSL_CTX_set_alpn_select_cb(ctx, janus_tls_alpn_select, context);
    }
    name_copies = (char **)calloc(name_count, sizeof(*name_copies));
    lengths = (size_t *)calloc(name_count, sizeof(*lengths));
    if (name_copies == NULL || lengths == NULL) {
        free(name_copies);
        free(lengths);
        SSL_CTX_free(ctx);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying TLS names");
        return -ENOMEM;
    }
    for (index = 0; index < name_count; index++) {
        if (names[index] == NULL || name_lens[index] == 0 || name_lens[index] > 255u) {
            while (index > 0) {
                index--;
                free(name_copies[index]);
            }
            free(name_copies);
            free(lengths);
            SSL_CTX_free(ctx);
            JANUS_ERROR_SET(error, -EINVAL, "invalid TLS certificate name");
            return -EINVAL;
        }
        name_copies[index] = (char *)malloc(name_lens[index] + 1u);
        if (name_copies[index] == NULL) {
            while (index > 0) {
                index--;
                free(name_copies[index]);
            }
            free(name_copies);
            free(lengths);
            SSL_CTX_free(ctx);
            JANUS_ERROR_SET(error, -ENOMEM, "out of memory copying TLS names");
            return -ENOMEM;
        }
        memcpy(name_copies[index], names[index], name_lens[index]);
        name_copies[index][name_lens[index]] = '\0';
        lengths[index] = name_lens[index];
    }
    certs = (janus_tls_named_cert_t *)realloc(context->certs,
                                              (context->cert_count + 1u) * sizeof(*context->certs));
    if (certs == NULL) {
        for (index = 0; index < name_count; index++) {
            free(name_copies[index]);
        }
        free(name_copies);
        free(lengths);
        SSL_CTX_free(ctx);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory tracking TLS certificates");
        return -ENOMEM;
    }
    context->certs = certs;
    cert = &context->certs[context->cert_count];
    cert->ctx = ctx;
    cert->names = name_copies;
    cert->name_lens = lengths;
    cert->name_count = name_count;
    context->cert_count++;
    return 0;
}

static bool janus_tls_client_auth_verified(janus_tls_client_auth_t mode) {
    return mode == JANUS_TLS_CLIENT_AUTH_REQUEST || mode == JANUS_TLS_CLIENT_AUTH_REQUIRE;
}

static bool janus_tls_client_auth_requires_cert(janus_tls_client_auth_t mode) {
    return mode == JANUS_TLS_CLIENT_AUTH_REQUIRE || mode == JANUS_TLS_CLIENT_AUTH_REQUIRE_ANY;
}

static int janus_tls_client_verify_cb(int preverify_ok, X509_STORE_CTX *store_ctx) {
    SSL *ssl = (SSL *)X509_STORE_CTX_get_ex_data(store_ctx, SSL_get_ex_data_X509_STORE_CTX_idx());
    janus_tls_context_t *context =
        ssl != NULL ? (janus_tls_context_t *)SSL_CTX_get_app_data(SSL_get_SSL_CTX(ssl)) : NULL;

    if (context == NULL) {
        return preverify_ok;
    }
    switch (context->client_auth) {
        case JANUS_TLS_CLIENT_AUTH_REQUEST_ANY:
        case JANUS_TLS_CLIENT_AUTH_REQUIRE_ANY:
            return 1;
        case JANUS_TLS_CLIENT_AUTH_OPTIONAL_NO_CA: {
            int verify_error;

            if (preverify_ok) {
                return 1;
            }
            verify_error = X509_STORE_CTX_get_error(store_ctx);
            switch (verify_error) {
                case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
                case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
                case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
                case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
                case X509_V_ERR_CERT_UNTRUSTED:
                    return 1;
                default:
                    return 0;
            }
        }
        default:
            return preverify_ok;
    }
}

static int janus_tls_ctx_set_client_auth(SSL_CTX *ctx, janus_tls_client_auth_t mode,
                                         const char *ca_path, const char *crl_path,
                                         unsigned int verify_depth, janus_error_t *error) {
    int verify = SSL_VERIFY_NONE;

    if (mode != JANUS_TLS_CLIENT_AUTH_NONE) {
        verify = SSL_VERIFY_PEER;
        if (janus_tls_client_auth_requires_cert(mode)) {
            verify |= SSL_VERIFY_FAIL_IF_NO_PEER_CERT;
        }
    }
    SSL_CTX_set_verify(ctx, verify,
                       mode == JANUS_TLS_CLIENT_AUTH_NONE ? NULL : janus_tls_client_verify_cb);
    if (mode == JANUS_TLS_CLIENT_AUTH_NONE) {
        return 0;
    }
    if (verify_depth != 0) {
        SSL_CTX_set_verify_depth(ctx, (int)verify_depth);
    }
    if (janus_tls_client_auth_verified(mode) &&
        X509_VERIFY_PARAM_set_purpose(SSL_CTX_get0_param(ctx), X509_PURPOSE_SSL_CLIENT) != 1) {
        janus_tls_set_ssl_error(error, -EINVAL, "failed to set TLS client certificate purpose");
        return -EINVAL;
    }
    if (ca_path != NULL) {
        STACK_OF(X509_NAME) * ca_names;

        if (SSL_CTX_load_verify_locations(ctx, ca_path, NULL) != 1) {
            janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS client CA");
            return -EINVAL;
        }
        if (verify != SSL_VERIFY_NONE) {
            ca_names = SSL_load_client_CA_file(ca_path);
            if (ca_names == NULL) {
                janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS client CA names");
                return -EINVAL;
            }
            SSL_CTX_set_client_CA_list(ctx, ca_names);
        }
    } else if (janus_tls_client_auth_verified(mode)) {
        if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
            janus_tls_set_ssl_error(error, -EINVAL, "failed to load default TLS verify paths");
            return -EINVAL;
        }
    }
    if (crl_path != NULL) {
        X509_STORE *store = SSL_CTX_get_cert_store(ctx);

        if (store == NULL || X509_STORE_load_locations(store, crl_path, NULL) != 1) {
            janus_tls_set_ssl_error(error, -EINVAL, "failed to load TLS client CRL");
            return -EINVAL;
        }
        if (X509_STORE_set_flags(store, X509_V_FLAG_CRL_CHECK | X509_V_FLAG_CRL_CHECK_ALL) != 1) {
            janus_tls_set_ssl_error(error, -EINVAL, "failed to enable TLS client CRL checking");
            return -EINVAL;
        }
    }
    return 0;
}

int janus_tls_context_set_client_auth(janus_tls_context_t *context, janus_tls_client_auth_t mode,
                                      const char *ca_path, const char *crl_path,
                                      unsigned int verify_depth, janus_error_t *error) {
    size_t index;
    int result;

    if (context == NULL || context->ctx == NULL ||
        (mode != JANUS_TLS_CLIENT_AUTH_NONE && mode != JANUS_TLS_CLIENT_AUTH_REQUEST &&
         mode != JANUS_TLS_CLIENT_AUTH_REQUIRE && mode != JANUS_TLS_CLIENT_AUTH_OPTIONAL_NO_CA &&
         mode != JANUS_TLS_CLIENT_AUTH_REQUEST_ANY && mode != JANUS_TLS_CLIENT_AUTH_REQUIRE_ANY)) {
        JANUS_ERROR_SET(error, -EINVAL, "invalid TLS client authentication arguments");
        return -EINVAL;
    }
    if (crl_path != NULL && mode == JANUS_TLS_CLIENT_AUTH_NONE) {
        JANUS_ERROR_SET(error, -EINVAL, "TLS client CRL requires client authentication");
        return -EINVAL;
    }
    context->client_auth = mode;
    result =
        janus_tls_ctx_set_client_auth(context->ctx, mode, ca_path, crl_path, verify_depth, error);
    if (result != 0) {
        return result;
    }
    for (index = 0; index < context->cert_count; index++) {
        result = janus_tls_ctx_set_client_auth(context->certs[index].ctx, mode, ca_path, crl_path,
                                               verify_depth, error);
        if (result != 0) {
            return result;
        }
    }
    return 0;
}

void janus_tls_context_destroy(janus_tls_context_t *context) {
    size_t index;
    size_t name_index;

    if (context == NULL) {
        return;
    }
    for (index = 0; index < context->cert_count; index++) {
        janus_tls_named_cert_t *cert = &context->certs[index];

        for (name_index = 0; name_index < cert->name_count; name_index++) {
            free(cert->names[name_index]);
        }
        free(cert->names);
        free(cert->name_lens);
        SSL_CTX_free(cert->ctx);
    }
    free(context->certs);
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

const char *janus_tls_connection_servername(janus_tls_connection_t *connection) {
    if (connection == NULL || connection->ssl == NULL) {
        return NULL;
    }
    return SSL_get_servername(connection->ssl, TLSEXT_NAMETYPE_host_name);
}

static int janus_tls_format_name(X509_NAME *name, char *out, size_t cap) {
    BIO *bio;
    int length;

    if (name == NULL || out == NULL || cap == 0) {
        return -EINVAL;
    }
    bio = BIO_new(BIO_s_mem());
    if (bio == NULL) {
        return -ENOMEM;
    }
    if (X509_NAME_print_ex(bio, name, 0, XN_FLAG_RFC2253) < 0) {
        BIO_free(bio);
        return -EIO;
    }
    length = BIO_read(bio, out, (int)(cap - 1u));
    BIO_free(bio);
    if (length < 0) {
        return -EIO;
    }
    out[length] = '\0';
    return 0;
}

static int janus_tls_format_fingerprint(X509 *cert, char *out, size_t cap) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    size_t offset = 0;
    unsigned int index;

    if (cert == NULL || out == NULL || cap < 3u) {
        return -EINVAL;
    }
    if (X509_digest(cert, EVP_sha256(), digest, &digest_len) != 1) {
        return -EIO;
    }
    for (index = 0; index < digest_len; index++) {
        if (index != 0) {
            if (offset + 1u >= cap) {
                break;
            }
            out[offset++] = ':';
        }
        if (offset + 2u >= cap) {
            break;
        }
        (void)snprintf(out + offset, cap - offset, "%02X", digest[index]);
        offset += 2u;
    }
    out[offset] = '\0';
    return 0;
}

int janus_tls_connection_client_certificate(janus_tls_connection_t *connection, char *subject,
                                            size_t subject_cap, char *issuer, size_t issuer_cap,
                                            char *fingerprint, size_t fingerprint_cap,
                                            int *verify_result) {
    X509 *cert;
    int result;

    if (connection == NULL || connection->ssl == NULL || subject == NULL || subject_cap == 0 ||
        issuer == NULL || issuer_cap == 0 || fingerprint == NULL || fingerprint_cap == 0) {
        return -EINVAL;
    }
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    cert = SSL_get1_peer_certificate(connection->ssl);
#else
    cert = SSL_get_peer_certificate(connection->ssl);
#endif
    if (cert == NULL) {
        return -ENOENT;
    }
    result = janus_tls_format_name(X509_get_subject_name(cert), subject, subject_cap);
    if (result == 0) {
        result = janus_tls_format_name(X509_get_issuer_name(cert), issuer, issuer_cap);
    }
    if (result == 0) {
        result = janus_tls_format_fingerprint(cert, fingerprint, fingerprint_cap);
    }
    if (result == 0 && verify_result != NULL) {
        *verify_result = (int)SSL_get_verify_result(connection->ssl);
    }
    X509_free(cert);
    return result;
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
