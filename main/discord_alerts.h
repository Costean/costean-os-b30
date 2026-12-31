/* Costean OS B30: queued Discord alerts. The webhook is never logged. */
#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char webhook[192];
    bool enabled;
    bool block_found;
    bool best_diff;
    bool offline;
    bool overheat;
    uint16_t status_minutes; /* 0 = off */
    uint16_t offline_after_s;
} discord_cfg_t;

void discord_alerts_init(void);
void discord_alerts_get(discord_cfg_t *out);
bool discord_alerts_set(const discord_cfg_t *cfg, char *err, size_t err_cap);
void discord_alerts_mask(char *out, size_t cap);
bool discord_alerts_configured(void);

void discord_alerts_notify_block(double diff, double network_diff, const char *pool);
void discord_alerts_notify_best(double diff);
/* Queues a test message. An explicit test is sent whenever a webhook is saved,
 * even if automatic alerts are disabled. */
bool discord_alerts_send_test(void);
bool discord_alerts_available(void);

/* Called about once a second from the monitor loop. Never blocks. */
void discord_alerts_tick(bool pool_connected, bool overheat_near,
                         float hashrate_ths, float temp_c, double best_diff,
                         uint32_t accepted, uint32_t rejected, uint32_t uptime_s);
/* queue a status line if Discord alerts are enabled. */
void discord_alerts_notify_status(const char *text);
