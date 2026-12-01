#include <stdio.h>
#include <string.h>

#include "janus/config/config.h"
#include "janus/core/buffer.h"
#include "janus/core/log.h"
#include "janus/core/mem_pool.h"
#include "janus/server/server.h"
#include "janus/version.h"

static void print_usage(FILE *out) {
    (void)fprintf(out,
                  "%s %s - reverse proxy and gateway\n"
                  "\n"
                  "Usage:\n"
                  "  janus version                                   print version\n"
                  "  janus help                                      print this help\n"
                  "  janus validate --config <file> [--adapter A]    validate configuration\n"
                  "  janus adapt --config <file> [--adapter A]       print canonical JSON\n"
                  "  janus run --config <file> [--adapter A]         run the HTTP server\n"
                  "\n"
                  "Adapter A is 'json' or 'caddyfile'. When omitted, the file extension\n"
                  "selects the adapter (.json uses JSON, anything else uses Caddyfile).\n",
                  JANUS_NAME, janus_version_string());
}

static int print_error(const char *prefix, const janus_error_t *error) {
    char message[256];

    janus_error_format(error, message, sizeof(message));
    (void)fprintf(stderr, "janus: %s: %s\n", prefix, message);
    return 1;
}

static int run_config_command(const char *command, int argc, char **argv) {
    const char *config_path = NULL;
    const char *adapter = NULL;
    janus_pool_t *pool;
    janus_config_t config;
    janus_error_t error;
    int index;

    for (index = 2; index < argc; index++) {
        if (strcmp(argv[index], "--config") == 0 || strcmp(argv[index], "-c") == 0) {
            if (index + 1 >= argc) {
                print_usage(stderr);
                return 2;
            }
            config_path = argv[++index];
        } else if (strcmp(argv[index], "--adapter") == 0 || strcmp(argv[index], "-a") == 0) {
            if (index + 1 >= argc) {
                print_usage(stderr);
                return 2;
            }
            adapter = argv[++index];
        } else {
            print_usage(stderr);
            return 2;
        }
    }

    if (config_path == NULL) {
        print_usage(stderr);
        return 2;
    }
    if (adapter != NULL && strcmp(adapter, "json") != 0 && strcmp(adapter, "caddyfile") != 0) {
        (void)fprintf(stderr, "janus: unknown adapter '%s'\n", adapter);
        return 2;
    }

    pool = janus_pool_create(0);
    if (pool == NULL) {
        (void)fprintf(stderr, "janus: out of memory\n");
        return 1;
    }

    janus_config_init(&config, pool);
    janus_error_clear(&error);
    if (janus_config_load_file(&config, config_path, adapter, &error) != 0) {
        janus_pool_destroy(pool);
        return print_error(config_path, &error);
    }

    if (strcmp(command, "run") == 0) {
        if (!config.has_http || config.http.server_count == 0) {
            janus_pool_destroy(pool);
            (void)fprintf(stderr, "janus: configuration has no HTTP servers\n");
            return 1;
        }

        for (;;) {
            janus_logger_t logger;
            int run_result;

            if (janus_log_init(&logger, stderr, config.logging.level, config.logging.json) != 0) {
                janus_pool_destroy(pool);
                (void)fprintf(stderr, "janus: failed to initialize logger\n");
                return 1;
            }
            janus_error_clear(&error);
            run_result = janus_server_run(&config, &logger, &error);
            janus_log_destroy(&logger);

            if (run_result == JANUS_SERVER_RUN_RELOAD) {
                janus_pool_t *next_pool = janus_pool_create(0);
                janus_config_t next_config;
                janus_error_t reload_error;

                if (next_pool == NULL) {
                    (void)fprintf(stderr, "janus: reload failed: out of memory\n");
                    continue;
                }
                janus_config_init(&next_config, next_pool);
                janus_error_clear(&reload_error);
                if (janus_config_load_file(&next_config, config_path, adapter, &reload_error) !=
                    0) {
                    char message[256];

                    janus_error_format(&reload_error, message, sizeof(message));
                    (void)fprintf(stderr, "janus: reload failed: %s; keeping old config\n",
                                  message);
                    janus_pool_destroy(next_pool);
                    continue;
                }
                if (!next_config.has_http || next_config.http.server_count == 0) {
                    (void)fprintf(stderr,
                                  "janus: reload failed: configuration has no HTTP servers; "
                                  "keeping old config\n");
                    janus_pool_destroy(next_pool);
                    continue;
                }

                janus_pool_destroy(pool);
                pool = next_pool;
                config = next_config;
                continue;
            }

            janus_pool_destroy(pool);
            if (run_result != 0) {
                return print_error(config_path, &error);
            }
            return 0;
        }
    }

    if (strcmp(command, "validate") == 0) {
        (void)printf("janus: configuration is valid\n");
    } else {
        janus_buffer_t output;

        if (janus_buffer_init(&output, 4096) != 0) {
            janus_pool_destroy(pool);
            (void)fprintf(stderr, "janus: out of memory\n");
            return 1;
        }
        if (janus_config_to_json(&config, &output, true) != 0) {
            janus_buffer_free(&output);
            janus_pool_destroy(pool);
            (void)fprintf(stderr, "janus: failed to serialize configuration\n");
            return 1;
        }
        if (janus_buffer_length(&output) > 0) {
            (void)fwrite(janus_buffer_const_data(&output), 1, janus_buffer_length(&output), stdout);
        }
        (void)fputc('\n', stdout);
        janus_buffer_free(&output);
    }

    janus_pool_destroy(pool);
    return 0;
}

int main(int argc, char **argv) {
    const char *command;

    if (argc < 2) {
        print_usage(stderr);
        return 2;
    }

    command = argv[1];

    if (strcmp(command, "version") == 0 || strcmp(command, "--version") == 0 ||
        strcmp(command, "-V") == 0) {
        (void)printf("%s %s\n", JANUS_NAME, janus_version_string());
        return 0;
    }

    if (strcmp(command, "help") == 0 || strcmp(command, "--help") == 0 ||
        strcmp(command, "-h") == 0) {
        print_usage(stdout);
        return 0;
    }

    if (strcmp(command, "validate") == 0 || strcmp(command, "adapt") == 0 ||
        strcmp(command, "run") == 0) {
        return run_config_command(command, argc, argv);
    }

    print_usage(stderr);
    return 2;
}
