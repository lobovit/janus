#ifndef JANUS_TESTS_JANUS_TEST_H
#define JANUS_TESTS_JANUS_TEST_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef int (*janus_test_fn)(void);

typedef struct janus_test_case {
    const char *name;
    janus_test_fn fn;
} janus_test_case_t;

#define JT_ASSERT(condition)                                                                       \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            (void)fprintf(stderr, "  %s:%d: assertion failed: %s\n", __FILE__, __LINE__,           \
                          #condition);                                                             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define JT_ASSERT_EQ_I64(actual, expected)                                                         \
    do {                                                                                           \
        long long jt_actual_ = (long long)(actual);                                                \
        long long jt_expected_ = (long long)(expected);                                            \
        if (jt_actual_ != jt_expected_) {                                                          \
            (void)fprintf(stderr, "  %s:%d: expected %lld, got %lld\n", __FILE__, __LINE__,        \
                          jt_expected_, jt_actual_);                                               \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define JT_ASSERT_EQ_U64(actual, expected)                                                         \
    do {                                                                                           \
        unsigned long long jt_actual_ = (unsigned long long)(actual);                              \
        unsigned long long jt_expected_ = (unsigned long long)(expected);                          \
        if (jt_actual_ != jt_expected_) {                                                          \
            (void)fprintf(stderr, "  %s:%d: expected %llu, got %llu\n", __FILE__, __LINE__,        \
                          jt_expected_, jt_actual_);                                               \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define JT_ASSERT_NULL(pointer)                                                                    \
    do {                                                                                           \
        if ((pointer) != NULL) {                                                                   \
            (void)fprintf(stderr, "  %s:%d: expected NULL\n", __FILE__, __LINE__);                 \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define JT_ASSERT_NOT_NULL(pointer)                                                                \
    do {                                                                                           \
        if ((pointer) == NULL) {                                                                   \
            (void)fprintf(stderr, "  %s:%d: expected non-NULL\n", __FILE__, __LINE__);             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define JT_ASSERT_STR_EQ(actual, expected)                                                         \
    do {                                                                                           \
        const char *jt_actual_ = (const char *)(actual);                                           \
        const char *jt_expected_ = (const char *)(expected);                                       \
        if (jt_actual_ == NULL || jt_expected_ == NULL || strcmp(jt_actual_, jt_expected_) != 0) { \
            (void)fprintf(stderr, "  %s:%d: strings differ: \"%s\" != \"%s\"\n", __FILE__,         \
                          __LINE__, jt_actual_ != NULL ? jt_actual_ : "(null)",                    \
                          jt_expected_ != NULL ? jt_expected_ : "(null)");                         \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define JT_ASSERT_MEM_EQ(actual, expected, length)                                                 \
    do {                                                                                           \
        const void *jt_actual_ = (actual);                                                         \
        const void *jt_expected_ = (expected);                                                     \
        size_t jt_length_ = (size_t)(length);                                                      \
        if (jt_actual_ == NULL || jt_expected_ == NULL ||                                          \
            memcmp(jt_actual_, jt_expected_, jt_length_) != 0) {                                   \
            (void)fprintf(stderr, "  %s:%d: memory blocks differ\n", __FILE__, __LINE__);          \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static inline int janus_test_run(const janus_test_case_t *tests, size_t count) {
    size_t failed = 0;
    size_t index;

    if (tests == NULL) {
        return 1;
    }

    for (index = 0; index < count; index++) {
        int result;

        (void)printf("[ RUN  ] %s\n", tests[index].name);
        result = tests[index].fn();
        if (result == 0) {
            (void)printf("[  OK  ] %s\n", tests[index].name);
        } else {
            (void)printf("[ FAIL ] %s\n", tests[index].name);
            failed++;
        }
    }

    (void)printf("\n%llu/%llu tests passed\n", (unsigned long long)(count - failed),
                 (unsigned long long)count);
    (void)fflush(stdout);
    return failed == 0 ? 0 : 1;
}

#endif /* JANUS_TESTS_JANUS_TEST_H */
