/* Costean OS B30: pure network diagnostics, validation and time-zone helpers. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NC_LAT_CAP       50
#define NC_PENDING_CAP   32
#define NC_HIST_CAP      120
#define NC_HIST_INTERVAL 30
#define NC_POOLS         3
#define NC_SCAN_CAP      32
#define NC_NO_LAT        0xFFFF

typedef struct {
    uint32_t us[NC_LAT_CAP];
    uint8_t head;   /* next write */
    uint8_t count;
    uint32_t total;
} nc_latency_t;

typedef struct {
    uint8_t count;
    double last_ms, avg_ms, min_ms, max_ms, jitter_ms;
} nc_lat_summary_t;

void nc_lat_clear(nc_latency_t *l);
void nc_lat_add(nc_latency_t *l, int64_t elapsed_us);
uint32_t nc_lat_at(const nc_latency_t *l, size_t i); /* oldest first */
void nc_lat_summary(const nc_latency_t *l, nc_lat_summary_t *out);

typedef struct {
    bool used;
    uint32_t id;
    int64_t sent_us;
} nc_pending_entry_t;
typedef struct { nc_pending_entry_t e[NC_PENDING_CAP]; } nc_pending_t;

void nc_pending_clear(nc_pending_t *p);
void nc_pending_add(nc_pending_t *p, uint32_t id, int64_t sent_us);
bool nc_pending_take(nc_pending_t *p, uint32_t id, int64_t now_us, int64_t *elapsed_us);
/* SV2 success can acknowledge several shares up to last_seq. Records one sample. */
bool nc_pending_take_batch(nc_pending_t *p, uint32_t last_seq, int64_t now_us, int64_t *elapsed_us);

typedef struct {
    uint32_t uptime_s;
    int8_t rssi;              /* INT8_MIN = no Wi-Fi signal */
    uint8_t probe_mask;       /* bit i: pool i value came from a TCP probe */
    uint16_t lat[NC_POOLS];   /* ms, NC_NO_LAT = none */
} nc_hist_sample_t;

typedef struct {
    nc_hist_sample_t s[NC_HIST_CAP];
    uint16_t head, count;
} nc_history_t;

void nc_hist_push(nc_history_t *h, const nc_hist_sample_t *s);
const nc_hist_sample_t *nc_hist_at(const nc_history_t *h, size_t i);
uint16_t nc_hist_encode_ms(double ms);

int nc_signal_quality(int rssi);
int nc_signal_bars(int rssi);

typedef struct {
    char ssid[33];
    int8_t rssi;
    uint8_t channel;
    uint8_t count;
    bool hidden;
    bool open;
    char security[24];
} nc_scan_ap_t;
typedef struct { nc_scan_ap_t ap[NC_SCAN_CAP]; uint8_t count; } nc_scan_t;
void nc_scan_add(nc_scan_t *s, const char *ssid, int rssi, uint8_t channel, const char *security, bool open);
void nc_scan_sort(nc_scan_t *s);

/* Host-order IPv4. Strict dotted decimal, no leading zeroes. */
bool nc_parse_ipv4(const char *s, uint32_t *out);
/* Returns NULL when valid, otherwise a human-readable error. */
const char *nc_validate_ip_cfg(bool dhcp, const char *ip, const char *netmask,
                               const char *gateway, const char *dns);
bool nc_valid_hostname(const char *s);
bool nc_valid_ntp_server(const char *s);

typedef struct {
    uint8_t kind;  /* 0 = Mm.w.d, 1 = Jn, 2 = n */
    uint16_t month, week, day;
    int32_t time_s;
} nc_tz_rule_t;
typedef struct {
    char std_name[16], dst_name[16];
    int32_t std_east;   /* seconds east of UTC */
    int32_t dst_east;
    bool has_dst;
    nc_tz_rule_t start, end;
} nc_tz_t;

bool nc_tz_parse(const char *s, nc_tz_t *out);
int32_t nc_tz_offset(const nc_tz_t *tz, int64_t epoch, const char **abbr);
/* Next UTC instant after epoch at which the time-zone offset may change; 0 if none. */
int64_t nc_tz_next_change(const nc_tz_t *tz, int64_t epoch);
/* Formats "YYYY-MM-DD HH:MM:SS ABBR". */
void nc_tz_format(const nc_tz_t *tz, int64_t epoch, char *out, size_t cap);

typedef struct {
    char ntp1[64];
    char ntp2[64];
    char zone[32];     /* friendly name, e.g. America/Toronto, or "custom" */
    char tz[64];       /* POSIX TZ */
} nc_time_cfg_t;
void nc_time_defaults(nc_time_cfg_t *c);
const char *nc_time_validate(const nc_time_cfg_t *c);
