/* Costean OS B30: firmware-side operational event timeline. */
#include "event_log.h"
#include "restart_report.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define EVENT_MAGIC 0xB305E7E1u

static uint32_t fnv(uint32_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

void event_store_clear(event_store_t *st)
{
    memset(st, 0, sizeof(*st));
    st->magic = EVENT_MAGIC;
    st->boot_id = 1;
    st->next_seq = 1;
}

uint32_t event_store_checksum(const event_store_t *st)
{
    uint32_t h = 2166136261u;
    h = fnv(h, &st->magic, sizeof(st->magic));
    h = fnv(h, &st->boot_id, sizeof(st->boot_id));
    h = fnv(h, &st->next_seq, sizeof(st->next_seq));
    h = fnv(h, &st->count, sizeof(st->count));
    h = fnv(h, &st->head, sizeof(st->head));
    h = fnv(h, st->rec, sizeof(st->rec));
    return h;
}

bool event_store_valid(const event_store_t *st)
{
    if (!st || st->magic != EVENT_MAGIC) return false;
    if (st->count > EVENT_LOG_CAP || st->head >= EVENT_LOG_CAP) return false;
    if (st->boot_id == 0 || st->next_seq == 0) return false;
    return st->check == event_store_checksum(st);
}

void event_store_seal(event_store_t *st)
{
    st->magic = EVENT_MAGIC;
    st->check = event_store_checksum(st);
}

size_t event_store_count(const event_store_t *st)
{
    return st->count;
}

const event_rec_t *event_store_at(const event_store_t *st, size_t i)
{
    if (i >= st->count) return NULL;
    size_t start = (st->head + EVENT_LOG_CAP - st->count) % EVENT_LOG_CAP;
    return &st->rec[(start + i) % EVENT_LOG_CAP];
}

void event_store_begin_boot(event_store_t *st)
{
    if (!event_store_valid(st)) {
        event_store_clear(st);
        event_store_seal(st);
        return;
    }
    st->boot_id++;
    for (uint32_t i = 0; i < st->count; i++) {
        size_t start = (st->head + EVENT_LOG_CAP - st->count) % EVENT_LOG_CAP;
        st->rec[(start + i) % EVENT_LOG_CAP].prev_boot = 1;
    }
    event_store_seal(st);
}

static void store_append_raw(event_store_t *st, const event_rec_t *r)
{
    st->rec[st->head] = *r;
    st->rec[st->head].msg[EVENT_MSG_LEN - 1] = '\0';
    st->head = (st->head + 1) % EVENT_LOG_CAP;
    if (st->count < EVENT_LOG_CAP) st->count++;
}

const event_rec_t *event_store_push(event_store_t *st, uint32_t uptime_ms, uint32_t epoch_s,
                                    event_sev_t sev, event_cat_t cat, const char *msg)
{
    event_rec_t r;
    memset(&r, 0, sizeof(r));
    r.seq = st->next_seq++;
    r.boot_id = st->boot_id;
    r.uptime_ms = uptime_ms;
    r.epoch_s = epoch_s;
    r.cat = (uint8_t)cat;
    r.sev = (uint8_t)sev;
    r.prev_boot = 0;
    snprintf(r.msg, sizeof(r.msg), "%s", msg ? msg : "");
    store_append_raw(st, &r);
    event_store_seal(st);
    size_t idx = (st->head + EVENT_LOG_CAP - 1) % EVENT_LOG_CAP;
    return &st->rec[idx];
}

void event_store_prepend_prev(event_store_t *st, const event_rec_t *recs, size_t n)
{
    if (!recs || n == 0) return;
    /* Rebuild: older restored records first, then what is already stored.
     * Cold boot restores into an empty store, which needs no extra memory. */
    if (n > EVENT_LOG_CAP) { recs += n - EVENT_LOG_CAP; n = EVENT_LOG_CAP; }
    if (st->count == 0) {
        st->head = 0;
        for (size_t i = 0; i < n; i++) {
            event_rec_t r = recs[i];
            r.prev_boot = 1;
            store_append_raw(st, &r);
        }
        event_store_seal(st);
        return;
    }
    size_t have = st->count;
    if (n + have > EVENT_LOG_CAP) have = EVENT_LOG_CAP - n;
    size_t skip = st->count - have; /* drop oldest existing if needed */
    /* 64 records are ~9 KB: far too much for the 3.5 KB main task stack. */
    event_rec_t *tmp = malloc((n + have) * sizeof(*tmp));
    if (!tmp) return;
    for (size_t i = 0; i < have; i++) tmp[n + i] = *event_store_at(st, skip + i);
    for (size_t i = 0; i < n; i++) {
        tmp[i] = recs[i];
        tmp[i].prev_boot = 1;
    }
    st->count = 0;
    st->head = 0;
    for (size_t i = 0; i < n + have; i++) store_append_raw(st, &tmp[i]);
    free(tmp);
    event_store_seal(st);
}

/* Continue sequence and boot numbering after events restored from flash. */
void event_store_restore_counters(event_store_t *st, const event_rec_t *recs, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (recs[i].seq >= st->next_seq && recs[i].seq != UINT32_MAX) st->next_seq = recs[i].seq + 1;
        if (recs[i].boot_id >= st->boot_id && recs[i].boot_id != UINT32_MAX) st->boot_id = recs[i].boot_id + 1;
    }
    event_store_seal(st);
}

size_t event_store_tail(const event_store_t *st, event_rec_t *out, size_t n)
{
    size_t cnt = st->count;
    if (n > cnt) n = cnt;
    for (size_t i = 0; i < n; i++) out[i] = *event_store_at(st, cnt - n + i);
    return n;
}

const char *event_cat_name(uint8_t cat)
{
    switch (cat) {
        case EV_CAT_POOL: return "pool";
        case EV_CAT_FAILOVER: return "failover";
        case EV_CAT_SAFETY: return "safety";
        case EV_CAT_TUNING: return "tuning";
        case EV_CAT_NETWORK: return "network";
        default: return "system";
    }
}

const char *event_sev_name(uint8_t sev)
{
    switch (sev) {
        case EV_WARN: return "warn";
        case EV_ERROR: return "error";
        default: return "info";
    }
}

#ifndef COSTEAN_HOST_TEST
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include "board_b30.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <time.h>

#define DIAG_NS "costean_diag"
#define STABLE_S 120
#define NVS_SAVE_PERIOD_S 300

/* The live ring lives in normal RAM; only the newest events are mirrored to RTC no-init
 * memory (RTC slow memory is 8 KB and shared), so they survive soft reboots. */
#define EVENT_RTC_KEEP 16
typedef struct {
    uint32_t magic;
    uint32_t boot_id;
    uint32_t next_seq;
    uint32_t count;
    event_rec_t rec[EVENT_RTC_KEEP];
    uint32_t check;
} event_rtc_t;
#define EVENT_RTC_MAGIC 0xB305E7C2u
static event_store_t s_store;
static RTC_NOINIT_ATTR event_rtc_t s_rtc;

static uint32_t rtc_checksum(const event_rtc_t *r)
{
    uint32_t h = 2166136261u ^ r->magic ^ r->boot_id ^ r->next_seq ^ r->count;
    const uint8_t *p = (const uint8_t *)r->rec;
    for (size_t i = 0; i < sizeof(r->rec); i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static void rtc_mirror(void)
{
    s_rtc.magic = EVENT_RTC_MAGIC;
    s_rtc.boot_id = s_store.boot_id;
    s_rtc.next_seq = s_store.next_seq;
    s_rtc.count = (uint32_t)event_store_tail(&s_store, s_rtc.rec, EVENT_RTC_KEEP);
    s_rtc.check = rtc_checksum(&s_rtc);
}
static SemaphoreHandle_t s_lock;
static uint32_t s_boots = 0;
static uint8_t s_quick = 0;
static bool s_unexpected = false;
static bool s_stable = false;
static bool s_dirty = false;
static uint32_t s_last_save_s = 0;
static esp_reset_reason_t s_reason;

/* Marks an orderly restart requested by the user (web reboot, OTA, factory reset). */
static RTC_NOINIT_ATTR uint32_t s_req_magic;
#define REQ_MAGIC 0x5A17B305u

static void lock(void) { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

const char *event_log_reset_reason(void)
{
    switch (s_reason) {
        case ESP_RST_POWERON: return "Power-on";
        case ESP_RST_EXT: return "External reset pin";
        case ESP_RST_SW: return "Software restart";
        case ESP_RST_PANIC: return "Software panic";
        case ESP_RST_INT_WDT: return "Interrupt watchdog";
        case ESP_RST_TASK_WDT: return "Task watchdog";
        case ESP_RST_WDT: return "Other watchdog";
        case ESP_RST_DEEPSLEEP: return "Deep sleep wake";
        case ESP_RST_BROWNOUT: return "Brownout";
        case ESP_RST_SDIO: return "SDIO";
        case ESP_RST_USB: return "USB";
        case ESP_RST_JTAG: return "JTAG";
        case ESP_RST_PWR_GLITCH: return "Power glitch";
        case ESP_RST_CPU_LOCKUP: return "CPU lock-up";
        default: return "Unknown";
    }
}

static bool reason_unexpected(esp_reset_reason_t r, bool requested)
{
    switch (r) {
        case ESP_RST_PANIC:
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:
        case ESP_RST_BROWNOUT:
        case ESP_RST_PWR_GLITCH:
        case ESP_RST_CPU_LOCKUP:
            return true;
        case ESP_RST_SW:
            return !requested;
        default:
            return false;
    }
}

static void nvs_save_counters(void)
{
    nvs_handle_t h;
    if (nvs_open(DIAG_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "boots", s_boots);
    nvs_set_u8(h, "quick", s_quick);
    nvs_commit(h);
    nvs_close(h);
}

static void nvs_save_events(void)
{
    /* Heap buffer keeps ~1 KB off the small main task stack. */
    event_rec_t *tail = malloc(EVENT_NVS_KEEP * sizeof(event_rec_t));
    if (!tail) return;
    lock();
    size_t n = event_store_tail(&s_store, tail, EVENT_NVS_KEEP);
    s_dirty = false;
    unlock();
    nvs_handle_t h;
    bool ok = false;
    if (n > 0 && nvs_open(DIAG_NS, NVS_READWRITE, &h) == ESP_OK) {
        ok = nvs_set_blob(h, "events", tail, n * sizeof(event_rec_t)) == ESP_OK;
        if (ok) ok = nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
    free(tail);
    if (!ok) s_dirty = true;
}

void event_log_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_reason = esp_reset_reason();
    bool requested = (s_req_magic == REQ_MAGIC);
    s_req_magic = 0;

    bool warm = s_rtc.magic == EVENT_RTC_MAGIC && s_rtc.count <= EVENT_RTC_KEEP &&
                s_rtc.boot_id > 0 && s_rtc.next_seq > 0 && s_rtc.check == rtc_checksum(&s_rtc);
    event_store_clear(&s_store);
    if (warm) {
        s_store.boot_id = s_rtc.boot_id + 1;
        s_store.next_seq = s_rtc.next_seq;
        for (uint32_t i = 0; i < s_rtc.count; i++) {
            event_rec_t r = s_rtc.rec[i];
            r.prev_boot = 1;
            r.msg[EVENT_MSG_LEN - 1] = '\0';
            s_store.rec[s_store.head] = r;
            s_store.head = (s_store.head + 1) % EVENT_LOG_CAP;
            s_store.count++;
        }
    }
    event_store_seal(&s_store);

    nvs_handle_t h;
    uint8_t quick_prev = 0;
    if (nvs_open(DIAG_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_get_u32(h, "boots", &s_boots);
        nvs_get_u8(h, "quick", &quick_prev);
        nvs_close(h);
    }
    s_boots++;

    if (!warm) {
        /* Cold boot (power cycle): RTC memory was lost. Restore the last few events from NVS. */
        event_rec_t saved[EVENT_NVS_KEEP];
        size_t len = sizeof(saved);
        if (nvs_open(DIAG_NS, NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_blob(h, "events", saved, &len) == ESP_OK && len % sizeof(event_rec_t) == 0) {
                size_t n = len / sizeof(event_rec_t);
                event_store_restore_counters(&s_store, saved, n);
                event_store_prepend_prev(&s_store, saved, n);
            }
            nvs_close(h);
        }
    }

    s_unexpected = reason_unexpected(s_reason, requested);
    if (s_unexpected) {
        s_quick = quick_prev < 250 ? (uint8_t)(quick_prev + 1) : quick_prev;
    } else {
        s_quick = 0;
    }
    nvs_save_counters();

    char msg[EVENT_MSG_LEN];
    snprintf(msg, sizeof(msg), "Boot #%lu: %s %s started, restart reason: %s%s",
             (unsigned long)s_boots, COSTEAN_FW_NAME, COSTEAN_FW_VERSION, event_log_reset_reason(),
             s_unexpected ? " (unexpected)" : "");
    event_log_record(s_unexpected ? EV_WARN : EV_INFO, EV_CAT_SYSTEM, "%s", msg);
    if (s_quick >= 3) {
        event_log_record(EV_WARN, EV_CAT_SYSTEM, "%u unexpected resets in a row", (unsigned)s_quick);
    }
}

void event_log_record(event_sev_t sev, event_cat_t cat, const char *fmt, ...)
{
    char msg[EVENT_MSG_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    time_t now = time(NULL);
    uint32_t epoch = now > 1700000000 ? (uint32_t)now : 0;
    uint32_t up = (uint32_t)(esp_timer_get_time() / 1000LL);
    lock();
    if (!event_store_valid(&s_store)) event_store_clear(&s_store);
    event_store_push(&s_store, up, epoch, sev, cat, msg);
    rtc_mirror();
    s_dirty = true;
    unlock();
    if (sev >= EV_WARN) restart_report_warning();
}

void event_log_tick(uint32_t uptime_s)
{
    if (!s_stable && uptime_s >= STABLE_S) {
        s_stable = true;
        if (s_quick) {
            s_quick = 0;
            nvs_save_counters();
        }
    }
    if (s_dirty && uptime_s - s_last_save_s >= NVS_SAVE_PERIOD_S) {
        s_last_save_s = uptime_s;
        nvs_save_events();
    }
}

void event_log_persist(void) { nvs_save_events(); }

void event_log_mark_restart_requested(void)
{
    s_req_magic = REQ_MAGIC;
    nvs_save_events();
}

uint32_t event_log_boot_count(void) { return s_boots; }
uint32_t event_log_quick_resets(void) { return s_quick; }
bool event_log_reset_unexpected(void) { return s_unexpected; }
uint32_t event_log_boot_id(void) { return s_store.boot_id; }

cJSON *event_log_json(void)
{
    cJSON *root = cJSON_CreateObject();
    time_t now = time(NULL);
    bool valid = now > 1700000000;
    int64_t up_ms = esp_timer_get_time() / 1000LL;
    cJSON_AddNumberToObject(root, "now_utc", valid ? (double)now : 0);
    cJSON_AddNumberToObject(root, "uptime_ms", (double)up_ms);
    cJSON_AddBoolToObject(root, "clock_valid", valid);
    cJSON_AddNumberToObject(root, "boot_epoch_s", valid ? (double)(now - up_ms / 1000) : 0);
    lock();
    cJSON_AddNumberToObject(root, "boot_id", s_store.boot_id);
    cJSON *arr = cJSON_AddArrayToObject(root, "events");
    size_t n = event_store_count(&s_store);
    for (size_t i = 0; i < n; i++) {
        const event_rec_t *e = event_store_at(&s_store, i);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "seq", e->seq);
        cJSON_AddNumberToObject(o, "boot_id", e->boot_id);
        cJSON_AddNumberToObject(o, "uptime_ms", e->uptime_ms);
        cJSON_AddNumberToObject(o, "epoch_s", e->epoch_s);
        cJSON_AddStringToObject(o, "category", event_cat_name(e->cat));
        cJSON_AddStringToObject(o, "severity", event_sev_name(e->sev));
        cJSON_AddBoolToObject(o, "prev_boot", e->prev_boot != 0);
        cJSON_AddStringToObject(o, "message", e->msg);
        cJSON_AddItemToArray(arr, o);
    }
    unlock();
    return root;
}
#endif
