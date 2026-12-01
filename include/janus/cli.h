/*
 * cli.h - Command-line parsing and help rendering.
 */
#ifndef JANUS_CLI_H
#define JANUS_CLI_H

#include <stdbool.h>
#include <stdio.h>

typedef enum janus_cli_action {
    JANUS_CLI_ACTION_CONFIG = 0,
    JANUS_CLI_ACTION_HELP,
    JANUS_CLI_ACTION_VERSION,
} janus_cli_action_t;

typedef struct janus_cli_result {
    janus_cli_action_t action;
    const char *command;
    const char *config_path;
    const char *adapter;
    const char *help_topic;
} janus_cli_result_t;

/**
 * janus_cli_parse - Parse argv into a command and its options.
 * @argc: argument count.
 * @argv: argument vector.
 * @out: receives the parsed command.
 * @error_stream: destination for parse errors.
 *
 * Return: 0 on success, -EINVAL on invalid usage.
 */
int janus_cli_parse(int argc, char **argv, janus_cli_result_t *out, FILE *error_stream);

/**
 * janus_cli_print_help - Print global or per-command help.
 * @out: destination stream.
 * @command: command name, or NULL for global help.
 */
void janus_cli_print_help(FILE *out, const char *command);

void janus_cli_print_version(FILE *out);

#endif /* JANUS_CLI_H */
