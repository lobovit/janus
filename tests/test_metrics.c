#include "janus_test.h"
#include "tests.h"

#include <string.h>

#include "janus/core/buffer.h"
#include "janus/server/metrics.h"

int test_metrics_render(void) {
    janus_buffer_t output;
    const char *data;
    size_t length;

    janus_metrics_record_request(200);
    janus_metrics_record_request(502);
    janus_metrics_record_connection(true);
    janus_metrics_record_connection(false);
    janus_metrics_record_io(10, 20);
    janus_metrics_record_upstream_error();
    janus_metrics_record_upstream_protocol_error();

    JT_ASSERT_EQ_I64(janus_buffer_init(&output, 512), 0);
    JT_ASSERT_EQ_I64(janus_metrics_render(&output), 0);
    data = (const char *)janus_buffer_const_data(&output);
    length = janus_buffer_length(&output);
    JT_ASSERT(length > 0);
    JT_ASSERT(strstr(data, "janus_metrics_requests_total") != NULL);
    JT_ASSERT(strstr(data, "janus_metrics_requests_2xx") != NULL);
    JT_ASSERT(strstr(data, "janus_metrics_requests_5xx") != NULL);
    JT_ASSERT(strstr(data, "janus_metrics_connections_total") != NULL);
    JT_ASSERT(strstr(data, "janus_metrics_upstream_errors") != NULL);
    JT_ASSERT(strstr(data, "janus_metrics_upstream_protocol_errors") != NULL);
    janus_buffer_free(&output);
    return 0;
}
