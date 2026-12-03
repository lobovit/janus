#include "janus/server/server.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "janus/core/deadline.h"

#define JANUS_MASTER_DRAIN_TIMEOUT_MS 10000u

#if defined(_WIN32)
#include "janus/platform/thread.h"

int janus_server_run(const janus_config_t *config, janus_logger_t *logger, janus_error_t *error) {
    if (config != NULL && config->process.master && logger != NULL) {
        JANUS_LOG_WARN(logger, "server", "master_process is POSIX-only; running threaded workers");
    }
    return janus_server_run_workers(config, logger, NULL, error);
}
#else
#include <grp.h>
#include <pwd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "janus/platform/thread.h"

static volatile sig_atomic_t janus_master_stop;
static volatile sig_atomic_t janus_master_reload;

static void janus_master_stop_handler(int signal_number) {
    (void)signal_number;
    janus_master_stop = 1;
}

static void janus_master_reload_handler(int signal_number) {
    (void)signal_number;
    janus_master_reload = 1;
}

static void janus_master_install_signals(void) {
    (void)signal(SIGTERM, janus_master_stop_handler);
    (void)signal(SIGINT, janus_master_stop_handler);
    (void)signal(SIGHUP, janus_master_reload_handler);
    (void)signal(SIGPIPE, SIG_IGN);
}

static void janus_master_sleep_ms(uint32_t milliseconds) {
    struct timespec delay;

    delay.tv_sec = (time_t)(milliseconds / 1000u);
    delay.tv_nsec = (long)((milliseconds % 1000u) * 1000000u);
    while (nanosleep(&delay, &delay) != 0 && errno == EINTR) {
    }
}

static size_t janus_master_worker_count(const janus_config_t *config) {
    size_t count = config->workers;
    unsigned int hardware;

    if (count == 0) {
        hardware = janus_thread_hardware_concurrency();
        count = hardware > 0u ? (size_t)hardware : 1u;
    }
    if (count > JANUS_MAX_WORKERS) {
        count = JANUS_MAX_WORKERS;
    }
    return count == 0 ? 1u : count;
}

static int janus_master_copy_name(const char *source, size_t length, char *destination,
                                  size_t capacity, janus_error_t *error, const char *field) {
    if (source == NULL || length == 0) {
        destination[0] = '\0';
        return 0;
    }
    if (length >= capacity) {
        JANUS_ERROR_SET(error, -EINVAL, "%s name is too long", field);
        return -EINVAL;
    }
    memcpy(destination, source, length);
    destination[length] = '\0';
    return 0;
}

static int janus_master_resolve_identity(const janus_config_t *config, char *user_name,
                                         size_t user_capacity, int *uid, int *gid,
                                         janus_error_t *error) {
    char group_name[65];
    int result;

    *uid = -1;
    *gid = -1;
    result = janus_master_copy_name(config->process.user, config->process.user_len, user_name,
                                    user_capacity, error, "user");
    if (result != 0) {
        return result;
    }
    result = janus_master_copy_name(config->process.group, config->process.group_len, group_name,
                                    sizeof(group_name), error, "group");
    if (result != 0) {
        return result;
    }
    if (user_name[0] != '\0') {
        struct passwd *entry = getpwnam(user_name);

        if (entry == NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "unknown user '%s'", user_name);
            return -EINVAL;
        }
        *uid = (int)entry->pw_uid;
        *gid = (int)entry->pw_gid;
    }
    if (group_name[0] != '\0') {
        struct group *entry = getgrnam(group_name);

        if (entry == NULL) {
            JANUS_ERROR_SET(error, -EINVAL, "unknown group '%s'", group_name);
            return -EINVAL;
        }
        *gid = (int)entry->gr_gid;
    }
    return 0;
}

static pid_t janus_master_spawn(const janus_config_t *config, janus_logger_t *logger,
                                const char *user_name, int uid, int gid, bool admin, bool health,
                                janus_error_t *error) {
    pid_t pid = fork();

    if (pid < 0) {
        JANUS_ERROR_SET(error, -errno, "fork failed: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        janus_config_t child = *config;
        janus_server_run_options_t options;
        janus_error_t child_error;
        int result;

        child.workers = 1;
        child.process.master = false;
        (void)signal(SIGTERM, SIG_DFL);
        (void)signal(SIGINT, SIG_DFL);
        (void)signal(SIGHUP, SIG_DFL);
        options.enable_admin = admin;
        options.enable_health = health;
        options.drop_privileges = uid >= 0 || gid >= 0;
        options.user = user_name[0] != '\0' ? user_name : NULL;
        options.uid = uid;
        options.gid = gid;
        janus_error_clear(&child_error);
        result = janus_server_run_workers(&child, logger, &options, &child_error);
        _exit(result == 0 || result == JANUS_SERVER_RUN_RELOAD ? 0 : 1);
    }
    return pid;
}

static void janus_master_signal_children(pid_t *pids, bool *alive, size_t count,
                                         int signal_number) {
    size_t index;

    for (index = 0; index < count; index++) {
        if (alive[index]) {
            (void)kill(pids[index], signal_number);
        }
    }
}

static void janus_master_wait_children(pid_t *pids, bool *alive, size_t count) {
    uint64_t deadline =
        janus_monotonic_ns() + ((uint64_t)JANUS_MASTER_DRAIN_TIMEOUT_MS * 1000000ULL);
    size_t index;

    for (index = 0; index < count; index++) {
        if (!alive[index]) {
            continue;
        }
        for (;;) {
            pid_t reaped = waitpid(pids[index], NULL, WNOHANG);

            if (reaped == pids[index] || (reaped < 0 && errno == ECHILD)) {
                alive[index] = false;
                break;
            }
            if (reaped < 0 && errno != EINTR) {
                alive[index] = false;
                break;
            }
            if (janus_monotonic_ns() >= deadline) {
                (void)kill(pids[index], SIGKILL);
                while (waitpid(pids[index], NULL, 0) < 0 && errno == EINTR) {
                }
                alive[index] = false;
                break;
            }
            janus_master_sleep_ms(20);
        }
    }
}

int janus_server_run(const janus_config_t *config, janus_logger_t *logger, janus_error_t *error) {
    size_t count;
    size_t index;
    pid_t *pids;
    bool *alive;
    char user_name[65];
    int uid = -1;
    int gid = -1;
    int result;

    if (config == NULL) {
        JANUS_ERROR_SET(error, -EINVAL, "config is NULL");
        return -EINVAL;
    }
    if (!config->process.master) {
        return janus_server_run_workers(config, logger, NULL, error);
    }
    count = janus_master_worker_count(config);
    pids = (pid_t *)calloc(count, sizeof(*pids));
    alive = (bool *)calloc(count, sizeof(*alive));
    if (pids == NULL || alive == NULL) {
        free(pids);
        free(alive);
        JANUS_ERROR_SET(error, -ENOMEM, "out of memory creating master process table");
        return -ENOMEM;
    }
    result = janus_master_resolve_identity(config, user_name, sizeof(user_name), &uid, &gid, error);
    if (result != 0) {
        free(pids);
        free(alive);
        return result;
    }
    janus_master_stop = 0;
    janus_master_reload = 0;
    janus_master_install_signals();

    for (index = 0; index < count; index++) {
        pid_t pid =
            janus_master_spawn(config, logger, user_name, uid, gid, index == 0, index == 0, error);

        if (pid < 0) {
            janus_master_signal_children(pids, alive, count, SIGTERM);
            janus_master_wait_children(pids, alive, count);
            free(pids);
            free(alive);
            return -EIO;
        }
        pids[index] = pid;
        alive[index] = true;
    }

    if (logger != NULL) {
        JANUS_LOG_INFO(logger, "server", "master started %zu worker process(es)", count);
    }

    for (;;) {
        if (janus_master_reload) {
            janus_master_signal_children(pids, alive, count, SIGTERM);
            janus_master_wait_children(pids, alive, count);
            free(pids);
            free(alive);
            return JANUS_SERVER_RUN_RELOAD;
        }
        if (janus_master_stop) {
            janus_master_signal_children(pids, alive, count, SIGTERM);
            janus_master_wait_children(pids, alive, count);
            free(pids);
            free(alive);
            return 0;
        }
        for (;;) {
            pid_t reaped = waitpid(-1, NULL, WNOHANG);
            size_t worker;

            if (reaped <= 0) {
                break;
            }
            for (worker = 0; worker < count; worker++) {
                if (alive[worker] && pids[worker] == reaped) {
                    alive[worker] = false;
                    break;
                }
            }
        }
        for (index = 0; index < count; index++) {
            if (!alive[index]) {
                janus_master_signal_children(pids, alive, count, SIGTERM);
                janus_master_wait_children(pids, alive, count);
                free(pids);
                free(alive);
                JANUS_ERROR_SET(error, -EIO, "worker process exited unexpectedly");
                return -EIO;
            }
        }
        janus_master_sleep_ms(100);
    }
}
#endif
