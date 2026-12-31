/* Costean OS B30: restart report serialization and rotation. Pure C. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define RR_KEEP 3
#define RR_LOG_CAP 1800
#define RR_REASON_LEN 40
#define RR_POOL_LEN 80

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t boot_id;
    uint32_t uptime_s;
    uint32_t reset_code;
    char reason[RR_REASON_LEN];
    float hashrate_ths;
    float chip_c;
    float board_c;
    float vr_c;
    float power_w;
    char pool[RR_POOL_LEN];
    uint32_t panic_pc;
    uint32_t panic_bt[8];
    uint8_t panic_bt_n;
    uint16_t log_len;
    char logs[RR_LOG_CAP];
    uint32_t check;
} rr_report_t;

typedef struct {
    rr_report_t r[RR_KEEP];
    uint8_t count; /* newest is index 0 */
} rr_history_t;

uint32_t rr_checksum(const rr_report_t *r);
void rr_seal(rr_report_t *r);
bool rr_valid(const rr_report_t *r);
/* Insert newest at front, drop the oldest beyond RR_KEEP. */
void rr_history_push(rr_history_t *h, const rr_report_t *r);
size_t rr_serialize(const rr_report_t *r, uint8_t *out, size_t cap);
bool rr_deserialize(const uint8_t *in, size_t len, rr_report_t *out);
#define RR_HISTORY_MAX (1 + RR_KEEP * (2 + sizeof(rr_report_t)))
size_t rr_history_serialize(const rr_history_t *h, uint8_t *out, size_t cap);
bool rr_history_deserialize(const uint8_t *in, size_t len, rr_history_t *out);
/* Copy the last 20 lines, bounded by cap (including the terminator). */
size_t rr_tail_logs(const char *in, size_t len, char *out, size_t cap);
