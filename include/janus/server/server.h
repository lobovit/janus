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

/**
 * janus_server_run - Run the HTTP server until SIGINT/SIGTERM.
 * @config: validated configuration.
 * @logger: optional logger.
 * @error: optional error context.
 *
 * Return: 0 when stopped by a signal, JANUS_SERVER_RUN_RELOAD when SIGHUP
 * requested a reload (POSIX), or negative errno on startup/runtime error.
 */
int janus_server_run(const janus_config_t *config, janus_logger_t *logger, janus_error_t *error);

#endif /* JANUS_SERVER_SERVER_H */
