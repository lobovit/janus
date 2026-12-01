#include "janus_test.h"
#include "tests.h"

#include <stdio.h>

#include "janus/cli.h"

static int jt_cli_parse(const char *const *arguments, size_t count, janus_cli_result_t *out) {
    char *argv[8];
    FILE *error_stream;
    size_t index;
    int result;

    if (count > sizeof(argv) / sizeof(argv[0])) {
        return -1;
    }
    for (index = 0; index < count; index++) {
        argv[index] = (char *)arguments[index];
    }
    error_stream = tmpfile();
    result = janus_cli_parse((int)count, argv, out, error_stream != NULL ? error_stream : stderr);
    if (error_stream != NULL) {
        (void)fclose(error_stream);
    }
    return result;
}

int test_cli_parse(void) {
    janus_cli_result_t result;
    static const char *const run_args[] = {"janus",     "run",       "--config",
                                           "Caddyfile", "--adapter", "caddyfile"};
    static const char *const short_args[] = {"janus", "validate", "-cfoo.json", "-ajson"};
    static const char *const equals_args[] = {"janus", "adapt", "--config=cfg.json",
                                              "--adapter=json"};
    static const char *const command_help_args[] = {"janus", "run", "--help"};
    static const char *const help_args[] = {"janus", "help", "validate"};
    static const char *const version_args[] = {"janus", "--version"};
    static const char *const missing_command_args[] = {"janus"};
    static const char *const unknown_command_args[] = {"janus", "bogus"};
    static const char *const missing_config_args[] = {"janus", "run"};
    static const char *const missing_value_args[] = {"janus", "run", "--config"};
    static const char *const unknown_option_args[] = {"janus", "run", "--bogus"};

    JT_ASSERT_EQ_I64(jt_cli_parse(run_args, 6, &result), 0);
    JT_ASSERT_EQ_I64(result.action, JANUS_CLI_ACTION_CONFIG);
    JT_ASSERT_STR_EQ(result.command, "run");
    JT_ASSERT_STR_EQ(result.config_path, "Caddyfile");
    JT_ASSERT_STR_EQ(result.adapter, "caddyfile");

    JT_ASSERT_EQ_I64(jt_cli_parse(short_args, 4, &result), 0);
    JT_ASSERT_STR_EQ(result.command, "validate");
    JT_ASSERT_STR_EQ(result.config_path, "foo.json");
    JT_ASSERT_STR_EQ(result.adapter, "json");

    JT_ASSERT_EQ_I64(jt_cli_parse(equals_args, 4, &result), 0);
    JT_ASSERT_STR_EQ(result.command, "adapt");
    JT_ASSERT_STR_EQ(result.config_path, "cfg.json");
    JT_ASSERT_STR_EQ(result.adapter, "json");

    JT_ASSERT_EQ_I64(jt_cli_parse(command_help_args, 3, &result), 0);
    JT_ASSERT_EQ_I64(result.action, JANUS_CLI_ACTION_HELP);
    JT_ASSERT_STR_EQ(result.help_topic, "run");

    JT_ASSERT_EQ_I64(jt_cli_parse(help_args, 3, &result), 0);
    JT_ASSERT_EQ_I64(result.action, JANUS_CLI_ACTION_HELP);
    JT_ASSERT_STR_EQ(result.help_topic, "validate");

    JT_ASSERT_EQ_I64(jt_cli_parse(version_args, 2, &result), 0);
    JT_ASSERT_EQ_I64(result.action, JANUS_CLI_ACTION_VERSION);

    JT_ASSERT(jt_cli_parse(missing_command_args, 1, &result) < 0);
    JT_ASSERT(jt_cli_parse(unknown_command_args, 2, &result) < 0);
    JT_ASSERT(jt_cli_parse(missing_config_args, 2, &result) < 0);
    JT_ASSERT(jt_cli_parse(missing_value_args, 3, &result) < 0);
    JT_ASSERT(jt_cli_parse(unknown_option_args, 3, &result) < 0);
    return 0;
}
