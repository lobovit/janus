/*
 * metrics.h - Process-wide proxy counters for the admin endpoint.
 */
#ifndef JANUS_SERVER_METRICS_H
#define JANUS_SERVER_METRICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "janus/core/buffer.h"

void janus_metrics_record_request(int status);
void janus_metrics_record_connection(bool open);
void janus_metrics_record_io(uint64_t bytes_read, uint64_t bytes_written);
void janus_metrics_record_upstream_error(void);
void janus_metrics_record_upstream_protocol_error(void);
void janus_metrics_record_upstream(const char *address, size_t length, bool success);
int janus_metrics_render(janus_buffer_t *output);

#endif /* JANUS_SERVER_METRICS_H */
