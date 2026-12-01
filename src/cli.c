#include "janus/cli.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include "janus/version.h"

typedef struct janus_cli_command {
    const char *name;
    const char *summary;
    const char *usage;
    bool takes_options;
} janus_cli_command_t;

typedef enum janus_cli_option_id {
    JANUS_CLI_OPTION_CONFIG = 0,
    JANUS_CLI_OPTION_ADAPTER,
    JANUS_CLI_OPTION_HELP,
} janus_cli_option_id_t;

typedef struct janus_cli_option {
    janus_cli_option_id_t id;
    char short_name;
    const char *long_name;
    bool takes_value;
    const char *value_name;
    const char *summary;
} janus_cli_option_t;

static const janus_cli_command_t janus_cli_commands[] = {
    {"run", "Run the HTTP server", "janus run --config <file> [--adapter <name>]", true},
    {"validate", "Validate configuration", "janus validate --config <file> [--adapter <name>]",
     true},
    {"adapt", "Print canonical JSON", "janus adapt --config <file> [--adapter <name>]", true},
    {"version", "Print version", "janus version", false},
    {"help", "Show help", "janus help [command]", false},
};

static const janus_cli_option_t janus_cli_options[] = {
    {JANUS_CLI_OPTION_CONFIG, 'c', "config", true, "<file>", "configuration file"},
    {JANUS_CLI_OPTION_ADAPTER, 'a', "adapter", true, "<name>", "force 'json' or 'caddyfile'"},
    {JANUS_CLI_OPTION_HELP, 'h', "help", false, NULL, "show this help"},
};

static const janus_cli_command_t *janus_cli_find_command(const char *name) {
    size_t index;

    for (index = 0; index < sizeof(janus_cli_commands) / sizeof(janus_cli_commands[0]); index++) {
        if (strcmp(janus_cli_commands[index].name, name) == 0) {
            return &janus_cli_commands[index];
        }
    }
    return NULL;
}

static const janus_cli_option_t *janus_cli_find_long_option(const char *name, size_t length) {
    size_t index;

    for (index = 0; index < sizeof(janus_cli_options) / sizeof(janus_cli_options[0]); index++) {
        const janus_cli_option_t *option = &janus_cli_options[index];

        if (strlen(option->long_name) == length && memcmp(option->long_name, name, length) == 0) {
            return option;
        }
    }
    return NULL;
}

static const janus_cli_option_t *janus_cli_find_short_option(char name) {
    size_t index;

    for (index = 0; index < sizeof(janus_cli_options) / sizeof(janus_cli_options[0]); index++) {
        if (janus_cli_options[index].short_name == name) {
            return &janus_cli_options[index];
        }
    }
    return NULL;
}

static int janus_cli_assign_option(janus_cli_result_t *out, const janus_cli_command_t *command,
                                   const janus_cli_option_t *option, const char *value) {
    switch (option->id) {
        case JANUS_CLI_OPTION_CONFIG:
            out->config_path = value;
            return 0;
        case JANUS_CLI_OPTION_ADAPTER:
            out->adapter = value;
            return 0;
        case JANUS_CLI_OPTION_HELP:
            out->action = JANUS_CLI_ACTION_HELP;
            out->help_topic = command->name;
            return 1;
        default:
            return -EINVAL;
    }
}

static int janus_cli_parse_options(int argc, char **argv, int first,
                                   const janus_cli_command_t *command, janus_cli_result_t *out,
                                   FILE *error_stream) {
    int index;

    for (index = first; index < argc; index++) {
        const char *argument = argv[index];
        const janus_cli_option_t *option;
        const char *value = NULL;
        int result;

        if (strcmp(argument, "--") == 0) {
            if (index + 1 < argc) {
                (void)fprintf(error_stream, "janus: unexpected argument '%s'\n", argv[index + 1]);
                return -EINVAL;
            }
            break;
        }
        if (argument[0] != '-' || argument[1] == '\0') {
            (void)fprintf(error_stream, "janus: unexpected argument '%s'\n", argument);
            return -EINVAL;
        }

        if (argument[1] == '-') {
            const char *name = argument + 2;
            const char *equals = strchr(name, '=');
            size_t name_len = equals != NULL ? (size_t)(equals - name) : strlen(name);

            option = janus_cli_find_long_option(name, name_len);
            if (option == NULL) {
                (void)fprintf(error_stream, "janus: unknown option '--%.*s'\n", (int)name_len,
                              name);
                return -EINVAL;
            }
            if (option->takes_value) {
                if (equals != NULL) {
                    value = equals + 1;
                } else if (index + 1 < argc) {
                    value = argv[++index];
                }
                if (value == NULL || value[0] == '\0') {
                    (void)fprintf(error_stream, "janus: option '--%s' requires a value\n",
                                  option->long_name);
                    return -EINVAL;
                }
            } else if (equals != NULL) {
                (void)fprintf(error_stream, "janus: option '--%s' takes no value\n",
                              option->long_name);
                return -EINVAL;
            }
        } else {
            char short_name = argument[1];

            option = janus_cli_find_short_option(short_name);
            if (option == NULL) {
                (void)fprintf(error_stream, "janus: unknown option '-%c'\n", short_name);
                return -EINVAL;
            }
            if (option->takes_value) {
                if (argument[2] != '\0') {
                    value = argument + 2;
                } else if (index + 1 < argc) {
                    value = argv[++index];
                }
                if (value == NULL || value[0] == '\0') {
                    (void)fprintf(error_stream, "janus: option '-%c' requires a value\n",
                                  short_name);
                    return -EINVAL;
                }
            } else if (argument[2] != '\0') {
                (void)fprintf(error_stream, "janus: option '-%c' takes no value\n", short_name);
                return -EINVAL;
            }
        }

        result = janus_cli_assign_option(out, command, option, value);
        if (result < 0) {
            return result;
        }
        if (result > 0) {
            return 1;
        }
    }

    if (out->config_path == NULL) {
        (void)fprintf(error_stream, "janus: command '%s' requires --config <file>\n",
                      command->name);
        return -EINVAL;
    }
    if (out->adapter != NULL && strcmp(out->adapter, "json") != 0 &&
        strcmp(out->adapter, "caddyfile") != 0) {
        (void)fprintf(error_stream, "janus: unknown adapter '%s'\n", out->adapter);
        return -EINVAL;
    }
    out->action = JANUS_CLI_ACTION_CONFIG;
    return 0;
}

int janus_cli_parse(int argc, char **argv, janus_cli_result_t *out, FILE *error_stream) {
    const janus_cli_command_t *command;
    const char *name;

    if (out == NULL || error_stream == NULL) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));
    if (argc < 2 || argv == NULL || argv[1] == NULL) {
        (void)fprintf(error_stream, "janus: missing command\n");
        return -EINVAL;
    }

    name = argv[1];
    if (strcmp(name, "version") == 0 || strcmp(name, "--version") == 0 || strcmp(name, "-V") == 0) {
        if (argc != 2) {
            (void)fprintf(error_stream, "janus: version takes no arguments\n");
            return -EINVAL;
        }
        out->action = JANUS_CLI_ACTION_VERSION;
        return 0;
    }
    if (strcmp(name, "help") == 0) {
        if (argc > 3) {
            (void)fprintf(error_stream, "janus: help accepts at most one command\n");
            return -EINVAL;
        }
        out->action = JANUS_CLI_ACTION_HELP;
        if (argc == 3) {
            if (janus_cli_find_command(argv[2]) == NULL) {
                (void)fprintf(error_stream, "janus: unknown command '%s'\n", argv[2]);
                return -EINVAL;
            }
            out->help_topic = argv[2];
        }
        return 0;
    }
    if (strcmp(name, "--help") == 0 || strcmp(name, "-h") == 0) {
        if (argc != 2) {
            (void)fprintf(error_stream, "janus: --help takes no arguments\n");
            return -EINVAL;
        }
        out->action = JANUS_CLI_ACTION_HELP;
        return 0;
    }

    command = janus_cli_find_command(name);
    if (command == NULL) {
        (void)fprintf(error_stream, "janus: unknown command '%s'\n", name);
        return -EINVAL;
    }
    out->command = command->name;
    if (!command->takes_options) {
        if (argc != 2) {
            (void)fprintf(error_stream, "janus: command '%s' takes no arguments\n", name);
            return -EINVAL;
        }
        out->action = JANUS_CLI_ACTION_HELP;
        out->help_topic = command->name;
        return 0;
    }

    {
        int result = janus_cli_parse_options(argc, argv, 2, command, out, error_stream);

        return result < 0 ? result : 0;
    }
}

void janus_cli_print_version(FILE *out) {
    (void)fprintf(out, "%s %s\n", JANUS_NAME, janus_version_string());
}

static void janus_cli_print_options(FILE *out) {
    size_t index;

    (void)fprintf(out, "Options:\n");
    for (index = 0; index < sizeof(janus_cli_options) / sizeof(janus_cli_options[0]); index++) {
        const janus_cli_option_t *option = &janus_cli_options[index];
        char syntax[96];
        int written;

        if (option->takes_value) {
            written = snprintf(syntax, sizeof(syntax), "  -%c, --%s %s", option->short_name,
                               option->long_name, option->value_name);
        } else {
            written = snprintf(syntax, sizeof(syntax), "  -%c, --%s", option->short_name,
                               option->long_name);
        }
        if (written < 0) {
            continue;
        }
        (void)fprintf(out, "%-30s %s\n", syntax, option->summary);
    }
}

void janus_cli_print_help(FILE *out, const char *command_name) {
    const janus_cli_command_t *command;
    size_t index;

    if (out == NULL) {
        return;
    }
    if (command_name == NULL) {
        (void)fprintf(out, "%s %s - reverse proxy and gateway\n\n", JANUS_NAME,
                      janus_version_string());
        (void)fprintf(out, "Usage:\n  janus <command> [options]\n\nCommands:\n");
        for (index = 0; index < sizeof(janus_cli_commands) / sizeof(janus_cli_commands[0]);
             index++) {
            (void)fprintf(out, "  %-9s %s\n", janus_cli_commands[index].name,
                          janus_cli_commands[index].summary);
        }
        (void)fprintf(out, "\nGlobal:\n  -h, --help       show this help\n");
        (void)fprintf(out, "  -V, --version    print version\n");
        (void)fprintf(out, "\nUse 'janus help <command>' for command help.\n");
        return;
    }

    command = janus_cli_find_command(command_name);
    if (command == NULL) {
        janus_cli_print_help(out, NULL);
        return;
    }

    (void)fprintf(out, "Usage: %s\n\n%s\n", command->usage, command->summary);
    if (command->takes_options) {
        (void)fprintf(out, "\n");
        janus_cli_print_options(out);
    }
}
