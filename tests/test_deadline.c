#include "janus_test.h"
#include "tests.h"

#include "janus/core/deadline.h"

int test_deadline_basic(void) {
    janus_deadline_t deadline;
    int64_t remaining;
    uint64_t now = janus_monotonic_ns();

    JT_ASSERT(now > 0);

    janus_deadline_clear(&deadline);
    JT_ASSERT(!janus_deadline_expired(&deadline));
    JT_ASSERT_EQ_I64(janus_deadline_remaining_ms(&deadline), -1);

    janus_deadline_set_ms(&deadline, 1000);
    JT_ASSERT(!janus_deadline_expired(&deadline));
    remaining = janus_deadline_remaining_ms(&deadline);
    JT_ASSERT(remaining > 0);
    JT_ASSERT(remaining <= 1000);

    janus_deadline_set_ms(&deadline, 0);
    JT_ASSERT(janus_deadline_expired(&deadline));
    JT_ASSERT_EQ_I64(janus_deadline_remaining_ms(&deadline), 0);

    return 0;
}
