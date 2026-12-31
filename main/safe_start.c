#include "safe_start.h"
#include "esp_system.h"
#include "nvs.h"
#include "event_log.h"
#include <string.h>

#define NS "costean_b30"
static ss_state_t s_ss;
static volatile int s_req;
static volatile bool s_starting;

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "hash_ok", s_ss.allowed ? 1 : 0);
    nvs_set_u8(h, "ss_crash", s_ss.crashes);
    nvs_set_u8(h, "ss_armed", s_ss.armed ? 1 : 0);
    nvs_set_u8(h, "ss_reason", s_ss.reason);
    nvs_commit(h);
    nvs_close(h);
}

void safe_start_boot(b30_config_t *cfg, b30_runtime_state_t *rt)
{
    (void)cfg; (void)rt;
    bool present = false;
    uint8_t val = 0, crashes = 0, armed = 0, reason = 0;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        present = nvs_get_u8(h, "hash_ok", &val) == ESP_OK;
        nvs_get_u8(h, "ss_crash", &crashes);
        nvs_get_u8(h, "ss_armed", &armed);
        nvs_get_u8(h, "ss_reason", &reason);
        nvs_close(h);
    }
    ss_state_load(&s_ss, present, val, crashes, armed != 0, reason);
    bool fell = ss_boot(&s_ss, ss_classify_reset((int)esp_reset_reason()));
    save();
    if (fell) {
        event_log_record(EV_ERROR, EV_CAT_SAFETY, "Safe start: hashing disabled after repeated unexpected restarts; boards stay unpowered until Start hashing");
    } else if (!s_ss.allowed) {
        event_log_record(EV_WARN, EV_CAT_SYSTEM, "Safe start: hashing off (%s); boards unpowered, fans 40%%", ss_reason_text(s_ss.reason));
    } else if (s_ss.crashes) {
        event_log_record(EV_WARN, EV_CAT_SAFETY, "Unexpected restart %u of %d before safe-start fallback", s_ss.crashes, SAFE_START_MAX_CRASHES + 1);
    }
}

bool safe_start_hashing_allowed(void) { return s_ss.allowed; }
const char *safe_start_reason(void) { return s_ss.allowed ? "" : ss_reason_text(s_ss.reason); }

void safe_start_tick(uint32_t hashing_seconds)
{
    if (ss_tick(&s_ss, hashing_seconds)) save();
}

void safe_start_request_start(void) { if (!s_ss.allowed) s_req = 1; }
void safe_start_request_return(void) { if (s_ss.allowed) s_req = 2; }
int safe_start_take_request(void) { int r = s_req; s_req = 0; return r; }

void safe_start_apply_start(void)
{
    ss_start(&s_ss);
    save();
    event_log_record(EV_INFO, EV_CAT_SYSTEM, "Start hashing: hashing allowed saved; powering boards in Eco");
}

void safe_start_apply_return(void)
{
    ss_return(&s_ss);
    save();
    event_log_record(EV_WARN, EV_CAT_SYSTEM, "Returned to safe start: hashing off, boards unpowered, fans 40%%");
}

bool safe_start_starting(void) { return s_starting; }
void safe_start_set_starting(bool v) { s_starting = v; }
