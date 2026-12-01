#include "janus_test.h"
#include "tests.h"

#include <limits.h>
#include <string.h>

#include "janus/core/error.h"

int test_error_set_clear(void) {
    janus_error_t err;
    char rendered[256];

    janus_error_clear(&err);
    JT_ASSERT_EQ_I64(err.code, 0);
    JT_ASSERT_NULL(err.file);
    JT_ASSERT_EQ_I64(err.line, 0);
    JT_ASSERT_STR_EQ(err.message, "");

    JANUS_ERROR_SET(&err, -EINVAL, "bad %s %d", "value", 7);
    JT_ASSERT_EQ_I64(err.code, -EINVAL);
    JT_ASSERT_STR_EQ(err.message, "bad value 7");
    JT_ASSERT_NOT_NULL(err.file);
    JT_ASSERT(err.line > 0);

    janus_error_format(&err, rendered, sizeof(rendered));
    JT_ASSERT(strstr(rendered, "bad value 7") != NULL);

    janus_error_clear(&err);
    JT_ASSERT_EQ_I64(err.code, 0);
    return 0;
}

int test_error_strerror(void) {
    char buffer[128];

    (void)janus_strerror(-EINVAL, buffer, sizeof(buffer));
    JT_ASSERT(buffer[0] != '\0');

    (void)janus_strerror(0, buffer, sizeof(buffer));
    JT_ASSERT_STR_EQ(buffer, "no error");

    (void)janus_strerror(INT_MIN, buffer, sizeof(buffer));
    JT_ASSERT(buffer[0] != '\0');

    return 0;
}
