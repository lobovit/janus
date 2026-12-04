/*
 * tls.h - OpenSSL-backed server-side TLS.
 *
 * TLS is optional at build time (make TLS=1). These declarations are always
 * available; calling them from a non-TLS build is a link error by design.
 * Public headers stay free of OpenSSL types.
 */
#ifndef JANUS_PLATFORM_TLS_H
#define JANUS_PLATFORM_TLS_H

#include <stdbool.h>
#include <stddef.h>

#include "janus/core/error.h"
#include "janus/platform/net.h"

typedef struct janus_tls_context janus_tls_context_t;
typedef struct janus_tls_client_context janus_tls_client_context_t;
typedef struct janus_tls_connection janus_tls_connection_t;

typedef enum janus_tls_client_auth {
    JANUS_TLS_CLIENT_AUTH_NONE = 0,
    JANUS_TLS_CLIENT_AUTH_REQUEST,
    JANUS_TLS_CLIENT_AUTH_REQUIRE,
    JANUS_TLS_CLIENT_AUTH_OPTIONAL_NO_CA,
    JANUS_TLS_CLIENT_AUTH_REQUEST_ANY,
    JANUS_TLS_CLIENT_AUTH_REQUIRE_ANY,
} janus_tls_client_auth_t;

int janus_tls_context_create(const char *cert_path, const char *key_path, janus_tls_context_t **out,
                             janus_error_t *error);
int janus_tls_context_set_alpn(janus_tls_context_t *context, const char *const *protocols,
                               size_t count, janus_error_t *error);
int janus_tls_context_add_certificate(janus_tls_context_t *context, const char *cert_path,
                                      const char *key_path, const char *const *names,
                                      const size_t *name_lens, size_t name_count,
                                      janus_error_t *error);
int janus_tls_context_set_client_auth(janus_tls_context_t *context, janus_tls_client_auth_t mode,
                                      const char *ca_path, const char *crl_path,
                                      unsigned int verify_depth, janus_error_t *error);
void janus_tls_context_destroy(janus_tls_context_t *context);

int janus_tls_accept(janus_tls_context_t *context, janus_socket_t fd, janus_tls_connection_t **out,
                     janus_error_t *error);
int janus_tls_accept_start(janus_tls_context_t *context, janus_socket_t fd,
                           janus_tls_connection_t **out, janus_error_t *error);
int janus_tls_accept_handshake(janus_tls_connection_t *connection, bool *done, bool *want_write,
                               janus_error_t *error);
int janus_tls_client_context_create(bool verify, janus_tls_client_context_t **out,
                                    janus_error_t *error);
int janus_tls_client_context_set_alpn(janus_tls_client_context_t *context,
                                      const char *const *protocols, size_t count,
                                      janus_error_t *error);
void janus_tls_client_context_destroy(janus_tls_client_context_t *context);
int janus_tls_client_start(janus_tls_client_context_t *context, janus_socket_t fd,
                           const char *server_name, janus_tls_connection_t **out,
                           janus_error_t *error);
int janus_tls_client_handshake(janus_tls_connection_t *connection, bool *done, bool *want_write,
                               janus_error_t *error);
int janus_tls_client_connect(janus_tls_client_context_t *context, janus_socket_t fd,
                             const char *server_name, janus_tls_connection_t **out,
                             janus_error_t *error);
void janus_tls_connection_destroy(janus_tls_connection_t *connection);

int janus_tls_connection_selected_alpn(janus_tls_connection_t *connection, const char **protocol,
                                       size_t *length);
const char *janus_tls_connection_servername(janus_tls_connection_t *connection);
int janus_tls_connection_client_certificate(janus_tls_connection_t *connection, char *subject,
                                            size_t subject_cap, char *issuer, size_t issuer_cap,
                                            char *fingerprint, size_t fingerprint_cap,
                                            int *verify_result);
int janus_tls_connection_set_alpn(janus_tls_connection_t *connection, const char *const *protocols,
                                  size_t count, janus_error_t *error);
int janus_tls_read(janus_tls_connection_t *connection, void *buffer, size_t length,
                   size_t *bytes_read);
int janus_tls_write(janus_tls_connection_t *connection, const void *buffer, size_t length,
                    size_t *bytes_written);
int janus_tls_shutdown(janus_tls_connection_t *connection);

#endif /* JANUS_PLATFORM_TLS_H */
