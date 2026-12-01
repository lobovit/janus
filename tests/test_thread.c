#include "janus_test.h"
#include "tests.h"

#include "janus/platform/thread.h"

static janus_mutex_t jt_thread_mutex;
static int jt_thread_counter;

static int jt_thread_worker(void *argument) {
    int iterations = *(int *)argument;
    int index;

    for (index = 0; index < iterations; index++) {
        janus_mutex_lock(&jt_thread_mutex);
        jt_thread_counter++;
        janus_mutex_unlock(&jt_thread_mutex);
    }
    return 0;
}

int test_thread_mutex(void) {
    enum { THREAD_COUNT = 4, ITERATIONS = 5000 };
    janus_thread_t threads[THREAD_COUNT];
    int index;
    int iterations = ITERATIONS;

    JT_ASSERT(janus_thread_hardware_concurrency() >= 1u);
    JT_ASSERT_EQ_I64(janus_mutex_init(&jt_thread_mutex), 0);

    jt_thread_counter = 0;
    for (index = 0; index < THREAD_COUNT; index++) {
        JT_ASSERT_EQ_I64(janus_thread_create(&threads[index], jt_thread_worker, &iterations), 0);
    }
    for (index = 0; index < THREAD_COUNT; index++) {
        JT_ASSERT_EQ_I64(janus_thread_join(&threads[index]), 0);
    }

    JT_ASSERT_EQ_I64(jt_thread_counter, THREAD_COUNT * ITERATIONS);
    janus_mutex_destroy(&jt_thread_mutex);
    return 0;
}
