#include "janus/platform/thread.h"

#include <errno.h>

#if defined(_WIN32)
#include <windows.h>

_Static_assert(sizeof(HANDLE) <= sizeof(((janus_thread_t *)0)->storage),
               "thread storage too small for HANDLE");
_Static_assert(sizeof(CRITICAL_SECTION) <= sizeof(((janus_mutex_t *)0)->storage),
               "mutex storage too small for CRITICAL_SECTION");

static DWORD WINAPI janus_thread_wrapper(LPVOID argument) {
    janus_thread_t *thread = (janus_thread_t *)argument;

    (void)thread->function(thread->argument);
    return 0;
}

int janus_thread_create(janus_thread_t *thread, janus_thread_fn_t function, void *argument) {
    HANDLE *handle;

    if (thread == NULL || function == NULL) {
        return -EINVAL;
    }
    thread->function = function;
    thread->argument = argument;
    handle = (HANDLE *)(void *)thread->storage;
    *handle = CreateThread(NULL, 0, janus_thread_wrapper, thread, 0, NULL);
    if (*handle == NULL) {
        return -EIO;
    }
    return 0;
}

int janus_thread_join(janus_thread_t *thread) {
    HANDLE *handle;
    DWORD result;

    if (thread == NULL) {
        return -EINVAL;
    }
    handle = (HANDLE *)(void *)thread->storage;
    if (*handle == NULL) {
        return -EINVAL;
    }
    result = WaitForSingleObject(*handle, INFINITE);
    (void)CloseHandle(*handle);
    *handle = NULL;
    return result == WAIT_OBJECT_0 ? 0 : -EIO;
}

unsigned int janus_thread_hardware_concurrency(void) {
    SYSTEM_INFO info;

    GetSystemInfo(&info);
    return info.dwNumberOfProcessors > 0 ? (unsigned int)info.dwNumberOfProcessors : 1u;
}

int janus_mutex_init(janus_mutex_t *mutex) {
    if (mutex == NULL) {
        return -EINVAL;
    }
    InitializeCriticalSection((CRITICAL_SECTION *)(void *)mutex->storage);
    return 0;
}

void janus_mutex_destroy(janus_mutex_t *mutex) {
    if (mutex != NULL) {
        DeleteCriticalSection((CRITICAL_SECTION *)(void *)mutex->storage);
    }
}

void janus_mutex_lock(janus_mutex_t *mutex) {
    if (mutex != NULL) {
        EnterCriticalSection((CRITICAL_SECTION *)(void *)mutex->storage);
    }
}

void janus_mutex_unlock(janus_mutex_t *mutex) {
    if (mutex != NULL) {
        LeaveCriticalSection((CRITICAL_SECTION *)(void *)mutex->storage);
    }
}

#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>

_Static_assert(sizeof(pthread_t) <= sizeof(((janus_thread_t *)0)->storage),
               "thread storage too small for pthread_t");
_Static_assert(sizeof(pthread_mutex_t) <= sizeof(((janus_mutex_t *)0)->storage),
               "mutex storage too small for pthread_mutex_t");

static void *janus_thread_wrapper(void *argument) {
    janus_thread_t *thread = (janus_thread_t *)argument;

    (void)thread->function(thread->argument);
    return NULL;
}

int janus_thread_create(janus_thread_t *thread, janus_thread_fn_t function, void *argument) {
    pthread_t *handle;
    int result;

    if (thread == NULL || function == NULL) {
        return -EINVAL;
    }
    thread->function = function;
    thread->argument = argument;
    handle = (pthread_t *)(void *)thread->storage;
    result = pthread_create(handle, NULL, janus_thread_wrapper, thread);
    return result == 0 ? 0 : -result;
}

int janus_thread_join(janus_thread_t *thread) {
    int result;

    if (thread == NULL) {
        return -EINVAL;
    }
    result = pthread_join(*(pthread_t *)(void *)thread->storage, NULL);
    return result == 0 ? 0 : -result;
}

unsigned int janus_thread_hardware_concurrency(void) {
    long count = sysconf(_SC_NPROCESSORS_ONLN);

    return count > 0 ? (unsigned int)count : 1u;
}

int janus_mutex_init(janus_mutex_t *mutex) {
    int result;

    if (mutex == NULL) {
        return -EINVAL;
    }
    result = pthread_mutex_init((pthread_mutex_t *)(void *)mutex->storage, NULL);
    return result == 0 ? 0 : -result;
}

void janus_mutex_destroy(janus_mutex_t *mutex) {
    if (mutex != NULL) {
        (void)pthread_mutex_destroy((pthread_mutex_t *)(void *)mutex->storage);
    }
}

void janus_mutex_lock(janus_mutex_t *mutex) {
    if (mutex != NULL) {
        (void)pthread_mutex_lock((pthread_mutex_t *)(void *)mutex->storage);
    }
}

void janus_mutex_unlock(janus_mutex_t *mutex) {
    if (mutex != NULL) {
        (void)pthread_mutex_unlock((pthread_mutex_t *)(void *)mutex->storage);
    }
}
#endif

void janus_thread_sleep_ms(uint32_t milliseconds) {
#if defined(_WIN32)
    Sleep((DWORD)milliseconds);
#else
    struct timespec request;

    request.tv_sec = (time_t)(milliseconds / 1000u);
    request.tv_nsec = (long)((milliseconds % 1000u) * 1000000u);
    while (nanosleep(&request, &request) != 0 && errno == EINTR) {
    }
#endif
}
