/* Costean OS B30: firmware-side operational event timeline.
 * Pure ring logic is host-testable; the ESP32 side keeps the ring in RTC no-init memory so
 * events survive soft reboots (marked "prev boot"), and mirrors the newest events to NVS at
 * most once every few minutes so a few survive a power cycle too. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#define EVENT_LOG_CAP        64
#define EVENT_MSG_LEN        120
#define EVENT_NVS_KEEP       8

typedef enum { EV_INFO = 0, EV_WARN = 1, EV_ERROR = 2 } event_sev_t;
typedef enum { EV_CAT_POOL = 0, EV_CAT_FAILOVER, EV_CAT_SAFETY, EV_CAT_TUNING, EV_CAT_SYSTEM, EV_CAT_NETWORK } event_cat_t;

typedef struct {
    uint32_t seq;        /* increasing across boots kept in RTC memory */
    uint32_t boot_id;
    uint32_t uptime_ms;  /* uptime within the boot that recorded it */
    uint32_t epoch_s;    /* wall clock when recorded, 0 if the clock was not synced */
    uint8_t cat;
    uint8_t sev;
    uint8_t prev_boot;   /* 1 if recorded before the current boot */
    char msg[EVENT_MSG_LEN];
} event_rec_t;

typedef struct {
    uint32_t magic;
    uint32_t boot_id;
    uint32_t next_seq;
    uint32_t count;      /* number of valid records, <= EVENT_LOG_CAP */
    uint32_t head;       /* index of the next write */
    event_rec_t rec[EVENT_LOG_CAP];
    uint32_t check;
} event_store_t;

/* ---- pure ring logic ---- */
void event_store_clear(event_store_t *st);
uint32_t event_store_checksum(const event_store_t *st);
bool event_store_valid(const event_store_t *st);
void event_store_seal(event_store_t *st);
/* Start a new boot: if the store is valid, kept events are marked prev_boot; otherwise reset. */
void event_store_begin_boot(event_store_t *st);
/* Add older events (e.g. restored from NVS) in front of existing ones, marked prev_boot. */
void event_store_prepend_prev(event_store_t *st, const event_rec_t *recs, size_t n);
const event_rec_t *event_store_push(event_store_t *st, uint32_t uptime_ms, uint32_t epoch_s,
                                    event_sev_t sev, event_cat_t cat, const char *msg);
/* Oldest-first access. */
void event_store_restore_counters(event_store_t *st, const event_rec_t *recs, size_t n);
size_t event_store_count(const event_store_t *st);
const event_rec_t *event_store_at(const event_store_t *st, size_t i);
/* Copy the newest n records, oldest first. Returns count copied. */
size_t event_store_tail(const event_store_t *st, event_rec_t *out, size_t n);
const char *event_cat_name(uint8_t cat);
const char *event_sev_name(uint8_t sev);

#ifndef COSTEAN_HOST_TEST
void event_log_init(void);
void event_log_record(event_sev_t sev, event_cat_t cat, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
/* Call from the 1 Hz loop: marks the boot stable after 120 s and persists events occasionally. */
void event_log_tick(uint32_t uptime_s);
void event_log_mark_restart_requested(void);
/* Persist the newest events now (used after a safety shutdown). */
void event_log_persist(void);
/* Diagnostics */
uint32_t event_log_boot_count(void);
uint32_t event_log_quick_resets(void);
bool event_log_reset_unexpected(void);
const char *event_log_reset_reason(void);
uint32_t event_log_boot_id(void);
/* JSON for /api/events (caller frees with cJSON / free). */
struct cJSON;
struct cJSON *event_log_json(void);
#endif
