/*
 * server.h - Single-threaded HTTP server runtime.
 *
 * Binds every configured listener, creates one router per server, polls for
 * readability and serves accepted connections synchronously. This baseline is
 * intentionally simple; the master/worker event-driven runtime replaces the
 * connection loop in a later milestone.
 */
#ifndef JANUS_SERVER_SERVER_H
#define JANUS_SERVER_SERVER_H

#include "janus/config/config.h"
#include "janus/core/error.h"
#include "janus/core/log.h"

#define JANUS_SERVER_RUN_RELOAD 1

typedef struct janus_server_run_options {
    bool enable_admin;
    bool enable_health;
    bool drop_privileges;
    const char *user;
    int uid;
    int gid;
} janus_server_run_options_t;

/**
 * janus_server_run - Run the HTTP server until SIGINT/SIGTERM.
 *
 * On POSIX with `master_process on` this supervises worker processes; otherwise
 * it runs the per-worker event loop in this process.
 *
 * Return: 0 when stopped by a signal, JANUS_SERVER_RUN_RELOAD when SIGHUP
 * requested a reload (POSIX), or negative errno on startup/runtime error.
 */
int janus_server_run(const janus_config_t *config, janus_logger_t *logger, janus_error_t *error);

/**
 * janus_server_run_workers - Run the threaded worker event loop in this process.
 * @options: optional privilege/admin/health switches (NULL enables all).
 */
int janus_server_run_workers(const janus_config_t *config, janus_logger_t *logger,
                             const janus_server_run_options_t *options, janus_error_t *error);

#endif /* JANUS_SERVER_SERVER_H */
