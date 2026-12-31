#include "restart_report.h"
#include "log_ring.h"
#include "event_log.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_private/panic_internal.h"
#include "esp_debug_helpers.h"
#include "esp_memory_utils.h"
#include "esp_cpu_utils.h"
#include "xtensa_context.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NS "costean_b30"
#define RTC_MAGIC 0xB308A11u
#define PERIOD_US (600LL * 1000000LL)
#define WARN_GAP_US (60LL * 1000000LL)
/* Leave room in NVS for the user's own settings. */
#define NVS_RESERVE_ENTRIES 96

typedef struct {
    uint32_t magic;
    rr_report_t snap;
} rtc_snap_t;

static RTC_NOINIT_ATTR rtc_snap_t s_rtc;
static RTC_NOINIT_ATTR uint32_t s_panic_magic;
static RTC_NOINIT_ATTR uint32_t s_panic_pc;
static RTC_NOINIT_ATTR uint32_t s_panic_bt[8];
static RTC_NOINIT_ATTR uint8_t s_panic_n;

static rr_history_t s_hist;
static rr_report_t s_live;
static char s_short[RR_REASON_LEN];
static int64_t s_last_nvs_us;
static uint32_t s_last_hash;
static bool s_have_live;
static bool s_warn_pending;
static bool s_written;

/* Linker wrap: record panic PC and backtrace before the normal handler reboots. */
void __real_esp_panic_handler(void *info);
void __wrap_esp_panic_handler(panic_info_t *p)
{
    if (s_panic_magic != RTC_MAGIC) {
        s_panic_pc = p ? (uint32_t)(uintptr_t)p->addr : 0;
        s_panic_n = 0;
        memset(s_panic_bt, 0, sizeof(s_panic_bt));
        if (p && p->frame) {
            const XtExcFrame *f = (const XtExcFrame *)p->frame;
            if (!s_panic_pc) s_panic_pc = (uint32_t)f->pc;
            esp_backtrace_frame_t fr = {
                .pc = (uint32_t)f->pc, .sp = (uint32_t)f->a1,
                .next_pc = (uint32_t)f->a0, .exc_frame = f
            };
            s_panic_bt[s_panic_n++] = esp_cpu_process_stack_pc(fr.pc);
            while (s_panic_n < 8 && fr.next_pc != 0 && esp_stack_ptr_is_sane(fr.sp) && (fr.sp & 3) == 0) {
                if (!esp_backtrace_get_next_frame(&fr)) break;
                s_panic_bt[s_panic_n++] = esp_cpu_process_stack_pc(fr.pc);
            }
        }
        s_panic_magic = RTC_MAGIC;
    }
    __real_esp_panic_handler(p);
}

static const char *reason_name(esp_reset_reason_t r)
{
    switch (r) {
        case ESP_RST_POWERON: return "Power-on";
        case ESP_RST_EXT: return "External reset";
        case ESP_RST_SW: return "Software restart";
        case ESP_RST_PANIC: return "Crash (panic)";
        case ESP_RST_INT_WDT: return "Interrupt watchdog";
        case ESP_RST_TASK_WDT: return "Task watchdog";
        case ESP_RST_WDT: return "Watchdog";
        case ESP_RST_BROWNOUT: return "Power dip (brownout)";
        case ESP_RST_DEEPSLEEP: return "Deep sleep";
        case ESP_RST_USB: return "USB reset";
        case ESP_RST_JTAG: return "JTAG reset";
        case ESP_RST_PWR_GLITCH: return "Power glitch";
        case ESP_RST_CPU_LOCKUP: return "CPU lock-up";
        default: return "Unknown";
    }
}

static void publish_rtc(void)
{
    /* Invalidate first so a reset during the copy cannot leave a valid partial snapshot. */
    s_rtc.magic = 0;
    memcpy(&s_rtc.snap, &s_live, sizeof(s_live));
    s_rtc.magic = RTC_MAGIC;
}

static bool write_blob(const char *key, const uint8_t *data, size_t len)
{
    nvs_stats_t stats;
    if (nvs_get_stats(NULL, &stats) == ESP_OK) {
        size_t need = (len + 31) / 32 + 3;
        if (stats.available_entries < need + NVS_RESERVE_ENTRIES) return false;
    }
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = nvs_set_blob(h, key, data, len);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

static void load_history(void)
{
    memset(&s_hist, 0, sizeof(s_hist));
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t len = 0;
    if (nvs_get_blob(h, "rr_hist", NULL, &len) == ESP_OK && len > 0 && len <= RR_HISTORY_MAX) {
        uint8_t *buf = malloc(len);
        if (buf) {
            if (nvs_get_blob(h, "rr_hist", buf, &len) == ESP_OK)
                rr_history_deserialize(buf, len, &s_hist);
            free(buf);
        }
    }
    nvs_close(h);
}

static bool load_nvs_snap(rr_report_t *out)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = false;
    size_t len = 0;
    if (nvs_get_blob(h, "rr_snap", NULL, &len) == ESP_OK && len > 0 && len <= sizeof(rr_report_t)) {
        uint8_t *buf = malloc(len);
        if (buf) {
            ok = nvs_get_blob(h, "rr_snap", buf, &len) == ESP_OK && rr_deserialize(buf, len, out);
            free(buf);
        }
    }
    nvs_close(h);
    return ok;
}

static void write_nvs_snap(void)
{
    int64_t now = esp_timer_get_time();
    uint32_t hsh = s_live.check;
    s_last_nvs_us = now;
    s_written = true;
    if (hsh == s_last_hash) return;
    uint8_t *buf = malloc(sizeof(s_live));
    if (!buf) return;
    size_t n = rr_serialize(&s_live, buf, sizeof(s_live));
    if (n && write_blob("rr_snap", buf, n)) s_last_hash = hsh;
    free(buf);
}

void restart_report_boot(void)
{
    load_history();
    esp_reset_reason_t why = esp_reset_reason();
    snprintf(s_short, sizeof(s_short), "%s", reason_name(why));

    /* The main task stack is only 3.5 KB, so use the live report buffer as scratch. */
    rr_report_t *prev = &s_live;
    memset(prev, 0, sizeof(*prev));
    bool cold = why == ESP_RST_POWERON || why == ESP_RST_BROWNOUT || why == ESP_RST_PWR_GLITCH;
    bool rtc_ok = !cold && s_rtc.magic == RTC_MAGIC && rr_valid(&s_rtc.snap);
    bool have = false;
    if (rtc_ok) {
        memcpy(prev, &s_rtc.snap, sizeof(*prev));
        have = true;
    } else if (load_nvs_snap(prev)) {
        have = true;
    }
    /* A power loss soon after boot must not record the same previous boot twice. */
    if (have && prev->boot_id && s_hist.count && s_hist.r[0].boot_id == prev->boot_id) have = false;

    if (have) {
        prev->reset_code = (uint32_t)why;
        snprintf(prev->reason, sizeof(prev->reason), "%s", reason_name(why));
        prev->panic_pc = 0;
        prev->panic_bt_n = 0;
        memset(prev->panic_bt, 0, sizeof(prev->panic_bt));
        if (!cold && s_panic_magic == RTC_MAGIC &&
            (why == ESP_RST_PANIC || why == ESP_RST_TASK_WDT || why == ESP_RST_INT_WDT || why == ESP_RST_WDT)) {
            prev->panic_pc = s_panic_pc;
            prev->panic_bt_n = s_panic_n > 8 ? 8 : s_panic_n;
            memcpy(prev->panic_bt, s_panic_bt, sizeof(prev->panic_bt));
        }
        /* Warm restarts retain the complete log up to the moment of reset. */
        if (rtc_ok) {
            char *tmp = malloc(4096);
            if (tmp) {
                log_ring_copy(tmp, 4096);
                char *mark = strstr(tmp, "--- SYSTEM RESTART ---\n");
                if (mark) {
                    memset(prev->logs, 0, sizeof(prev->logs));
                    prev->log_len = (uint16_t)rr_tail_logs(tmp, (size_t)(mark - tmp), prev->logs, sizeof(prev->logs));
                }
                free(tmp);
            }
        }
        rr_seal(prev);
        rr_history_push(&s_hist, prev);
        uint8_t *buf = malloc(RR_HISTORY_MAX);
        if (buf) {
            size_t n = rr_history_serialize(&s_hist, buf, RR_HISTORY_MAX);
            if (n) write_blob("rr_hist", buf, n);
            free(buf);
        }
    }

    s_panic_magic = 0;
    /* Start a snapshot now so a crash during startup is still recorded. */
    memset(&s_live, 0, sizeof(s_live));
    s_live.boot_id = event_log_boot_count();
    rr_seal(&s_live);
    publish_rtc();
    s_last_nvs_us = esp_timer_get_time();
}

void restart_report_note_stats(float hashrate_ths, float chip_c, float board_c, float vr_c, float power_w,
                               const char *pool, uint32_t uptime_s)
{
    memset(&s_live, 0, sizeof(s_live));
    s_live.boot_id = event_log_boot_count();
    s_live.uptime_s = uptime_s;
    s_live.hashrate_ths = hashrate_ths;
    s_live.chip_c = chip_c;
    s_live.board_c = board_c;
    s_live.vr_c = vr_c;
    s_live.power_w = power_w;
    snprintf(s_live.pool, sizeof(s_live.pool), "%s", pool ? pool : "");
    char *tmp = malloc(4096);
    if (tmp) {
        size_t n = log_ring_copy(tmp, 4096);
        s_live.log_len = (uint16_t)rr_tail_logs(tmp, n, s_live.logs, sizeof(s_live.logs));
        free(tmp);
    } else {
        /* Keep the previous logs if memory is temporarily short. */
        memcpy(s_live.logs, s_rtc.snap.logs, sizeof(s_live.logs));
        s_live.log_len = s_rtc.snap.log_len < RR_LOG_CAP ? s_rtc.snap.log_len : 0;
    }
    rr_seal(&s_live);
    publish_rtc();
    s_have_live = true;
}

void restart_report_tick(uint32_t uptime_s)
{
    (void)uptime_s;
    if (!s_have_live) return;
    int64_t now = esp_timer_get_time();
    int64_t elapsed = now - s_last_nvs_us;
    bool warn = __atomic_load_n(&s_warn_pending, __ATOMIC_SEQ_CST);
    if (elapsed >= PERIOD_US || (warn && (!s_written || elapsed >= WARN_GAP_US))) {
        __atomic_store_n(&s_warn_pending, false, __ATOMIC_SEQ_CST);
        write_nvs_snap();
    }
}

void restart_report_warning(void)
{
    /* Defer flash I/O to the main loop; callers include mining tasks. */
    __atomic_store_n(&s_warn_pending, true, __ATOMIC_SEQ_CST);
}

const char *restart_report_short_reason(void) { return s_short[0] ? s_short : "Unknown"; }

void restart_report_history(rr_history_t *out) { *out = s_hist; }
