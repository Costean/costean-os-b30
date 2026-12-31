#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "restart_core.h"

void restart_report_boot(void);
void restart_report_note_stats(float hashrate_ths, float chip_c, float board_c, float vr_c, float power_w,
                               const char *pool, uint32_t uptime_s);
void restart_report_tick(uint32_t uptime_s);
void restart_report_warning(void);
const char *restart_report_short_reason(void);
/* Copies history, newest first. */
void restart_report_history(rr_history_t *out);
