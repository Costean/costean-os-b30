#pragma once
#include <stddef.h>
#include <stdint.h>

void log_ring_init(void);
size_t log_ring_copy(char *out_buf, size_t out_cap);
void log_ring_clear(void);

/* Copy up to max_lines of the most recent log lines that contain any of the given
 * keywords (case-sensitive), oldest first, newline separated. Returns bytes written. */
size_t log_ring_recent_events(char *out_buf, size_t out_cap, size_t max_lines,
                             const char *const *keywords, size_t keyword_count);
