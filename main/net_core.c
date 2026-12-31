/* Costean OS B30: pure network diagnostics, validation and time-zone helpers.
 * No ESP-IDF dependencies, so every function here is covered by host tests. */
#include "net_core.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <limits.h>

/* ======================= Latency ring ======================= */

void nc_lat_clear(nc_latency_t *l)
{
    memset(l, 0, sizeof(*l));
}

void nc_lat_add(nc_latency_t *l, int64_t elapsed_us)
{
    if (elapsed_us < 0) return;
    if (elapsed_us > 600000000LL) elapsed_us = 600000000LL; /* cap at 10 min */
    l->us[l->head] = (uint32_t)elapsed_us;
    l->head = (uint8_t)((l->head + 1) % NC_LAT_CAP);
    if (l->count < NC_LAT_CAP) l->count++;
    l->total++;
}

uint32_t nc_lat_at(const nc_latency_t *l, size_t i)
{
    if (i >= l->count) return 0;
    size_t start = (l->head + NC_LAT_CAP - l->count) % NC_LAT_CAP;
    return l->us[(start + i) % NC_LAT_CAP];
}

void nc_lat_summary(const nc_latency_t *l, nc_lat_summary_t *out)
{
    memset(out, 0, sizeof(*out));
    out->count = l->count;
    if (!l->count) return;
    double sum = 0, mn = 1e18, mx = 0, jit = 0;
    for (size_t i = 0; i < l->count; i++) {
        double v = nc_lat_at(l, i) / 1000.0;
        sum += v;
        if (v < mn) mn = v;
        if (v > mx) mx = v;
        if (i > 0) jit += fabs(v - nc_lat_at(l, i - 1) / 1000.0);
    }
    out->last_ms = nc_lat_at(l, l->count - 1) / 1000.0;
    out->avg_ms = sum / l->count;
    out->min_ms = mn;
    out->max_ms = mx;
    out->jitter_ms = l->count > 1 ? jit / (l->count - 1) : 0.0;
}

/* ======================= Pending share table ======================= */

void nc_pending_clear(nc_pending_t *p)
{
    memset(p, 0, sizeof(*p));
}

void nc_pending_add(nc_pending_t *p, uint32_t id, int64_t sent_us)
{
    int slot = -1, oldest = 0;
    for (int i = 0; i < NC_PENDING_CAP; i++) {
        if (p->e[i].used && p->e[i].id == id) { slot = i; break; }
        if (!p->e[i].used && slot < 0) slot = i;
        if (p->e[i].sent_us < p->e[oldest].sent_us) oldest = i;
    }
    if (slot < 0) slot = oldest;
    p->e[slot].used = true;
    p->e[slot].id = id;
    p->e[slot].sent_us = sent_us;
}

bool nc_pending_take(nc_pending_t *p, uint32_t id, int64_t now_us, int64_t *elapsed_us)
{
    for (int i = 0; i < NC_PENDING_CAP; i++) {
        if (p->e[i].used && p->e[i].id == id) {
            p->e[i].used = false;
            if (elapsed_us) *elapsed_us = now_us - p->e[i].sent_us;
            return now_us >= p->e[i].sent_us;
        }
    }
    return false;
}

bool nc_pending_take_batch(nc_pending_t *p, uint32_t last_seq, int64_t now_us, int64_t *elapsed_us)
{
    int exact = -1, best = -1;
    for (int i = 0; i < NC_PENDING_CAP; i++) {
        if (!p->e[i].used || p->e[i].id > last_seq) continue;
        if (p->e[i].id == last_seq) exact = i;
        if (best < 0 || p->e[i].id > p->e[best].id) best = i;
    }
    int pick = exact >= 0 ? exact : best;
    if (pick < 0) return false;
    int64_t sent = p->e[pick].sent_us;
    for (int i = 0; i < NC_PENDING_CAP; i++) {
        if (p->e[i].used && p->e[i].id <= last_seq) p->e[i].used = false;
    }
    if (elapsed_us) *elapsed_us = now_us - sent;
    return now_us >= sent;
}

/* ======================= History ring ======================= */

void nc_hist_push(nc_history_t *h, const nc_hist_sample_t *s)
{
    h->s[h->head] = *s;
    h->head = (uint16_t)((h->head + 1) % NC_HIST_CAP);
    if (h->count < NC_HIST_CAP) h->count++;
}

const nc_hist_sample_t *nc_hist_at(const nc_history_t *h, size_t i)
{
    if (i >= h->count) return NULL;
    size_t start = (h->head + NC_HIST_CAP - h->count) % NC_HIST_CAP;
    return &h->s[(start + i) % NC_HIST_CAP];
}

uint16_t nc_hist_encode_ms(double ms)
{
    if (!(ms >= 0.0)) return NC_NO_LAT;
    if (ms > 60000.0) ms = 60000.0;
    return (uint16_t)(ms + 0.5);
}

/* ======================= Signal ======================= */

int nc_signal_quality(int rssi)
{
    if (rssi >= 0) return 0;
    if (rssi <= -100) return 0;
    if (rssi >= -50) return 100;
    return 2 * (rssi + 100);
}

int nc_signal_bars(int rssi)
{
    if (rssi >= 0) return 0;
    if (rssi >= -55) return 4;
    if (rssi >= -67) return 3;
    if (rssi >= -75) return 2;
    if (rssi >= -85) return 1;
    return 0;
}

/* ======================= Scan list ======================= */

void nc_scan_add(nc_scan_t *s, const char *ssid, int rssi, uint8_t channel, const char *security, bool open)
{
    bool hidden = !ssid || !ssid[0];
    if (rssi > 0) rssi = 0;
    if (rssi < -127) rssi = -127;
    if (!hidden) {
        for (int i = 0; i < s->count; i++) {
            nc_scan_ap_t *a = &s->ap[i];
            if (!a->hidden && strcmp(a->ssid, ssid) == 0) {
                if (a->count < 255) a->count++;
                if (rssi > a->rssi) {
                    a->rssi = (int8_t)rssi;
                    a->channel = channel;
                    snprintf(a->security, sizeof(a->security), "%s", security ? security : "");
                    a->open = open;
                }
                return;
            }
        }
    }
    nc_scan_ap_t tmp;
    if (s->count >= NC_SCAN_CAP) {
        /* Full: replace the weakest entry if the new one is stronger. */
        int weak = 0;
        for (int i = 1; i < s->count; i++) if (s->ap[i].rssi < s->ap[weak].rssi) weak = i;
        if (rssi <= s->ap[weak].rssi) return;
        memmove(&s->ap[weak], &s->ap[weak + 1], sizeof(nc_scan_ap_t) * (size_t)(s->count - weak - 1));
        s->count--;
    }
    memset(&tmp, 0, sizeof(tmp));
    snprintf(tmp.ssid, sizeof(tmp.ssid), "%s", hidden ? "" : ssid);
    tmp.rssi = (int8_t)rssi;
    tmp.channel = channel;
    tmp.count = 1;
    tmp.hidden = hidden;
    tmp.open = open;
    snprintf(tmp.security, sizeof(tmp.security), "%s", security ? security : "");
    s->ap[s->count++] = tmp;
}

void nc_scan_sort(nc_scan_t *s)
{
    for (int i = 1; i < s->count; i++) {
        nc_scan_ap_t key = s->ap[i];
        int j = i - 1;
        while (j >= 0 && s->ap[j].rssi < key.rssi) {
            s->ap[j + 1] = s->ap[j];
            j--;
        }
        s->ap[j + 1] = key;
    }
}

/* ======================= IP validation ======================= */

bool nc_parse_ipv4(const char *s, uint32_t *out)
{
    if (!s) return false;
    uint32_t v = 0;
    for (int part = 0; part < 4; part++) {
        if (!isdigit((unsigned char)*s)) return false;
        if (*s == '0' && isdigit((unsigned char)s[1])) return false; /* leading zero */
        int val = 0, digits = 0;
        while (isdigit((unsigned char)*s)) {
            val = val * 10 + (*s - '0');
            if (++digits > 3 || val > 255) return false;
            s++;
        }
        v = (v << 8) | (uint32_t)val;
        if (part < 3) {
            if (*s != '.') return false;
            s++;
        }
    }
    if (*s != '\0') return false;
    if (out) *out = v;
    return true;
}

static bool contiguous_mask(uint32_t m)
{
    uint32_t inv = ~m;
    return (inv & (inv + 1)) == 0;
}

const char *nc_validate_ip_cfg(bool dhcp, const char *ip, const char *netmask,
                               const char *gateway, const char *dns)
{
    if (dhcp) return NULL;
    uint32_t a, m, g;
    if (!ip || !ip[0]) return "Static IP: IP address is required";
    if (!nc_parse_ipv4(ip, &a)) return "Static IP: IP address is not a valid IPv4 address";
    if ((a >> 24) == 0 || (a >> 24) >= 224 || (a >> 24) == 127) return "Static IP: IP address must be a unicast address";
    if (netmask && netmask[0]) {
        if (!nc_parse_ipv4(netmask, &m) || !contiguous_mask(m) || m == 0) return "Static IP: netmask is not valid";
    } else {
        m = 0xFFFFFF00u;
    }
    if (gateway && gateway[0]) {
        if (!nc_parse_ipv4(gateway, &g)) return "Static IP: gateway is not a valid IPv4 address";
        if ((g & m) != (a & m)) return "Static IP: gateway is not in the same subnet as the IP address";
    }
    if (dns && dns[0] && !nc_parse_ipv4(dns, NULL)) return "Static IP: DNS server is not a valid IPv4 address";
    return NULL;
}

static bool host_chars_ok(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n == 0 || n > max) return false;
    if (s[0] == '-' || s[0] == '.' || s[n - 1] == '-' || s[n - 1] == '.') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!(isalnum(c) || c == '-' || c == '.')) return false;
    }
    return true;
}

bool nc_valid_hostname(const char *s)
{
    if (!s || !host_chars_ok(s, 31)) return false;
    return strchr(s, '.') == NULL;
}

bool nc_valid_ntp_server(const char *s)
{
    if (!s) return false;
    if (!s[0]) return true; /* optional */
    if (nc_parse_ipv4(s, NULL)) return true;
    return host_chars_ok(s, 63);
}

/* ======================= POSIX TZ ======================= */

static bool tz_name(const char **p, char *out, size_t cap)
{
    const char *s = *p;
    size_t n = 0;
    if (*s == '<') {
        s++;
        while (*s && *s != '>') {
            if (n + 1 < cap) out[n++] = *s;
            s++;
        }
        if (*s != '>' || n < 3) return false;
        s++;
    } else {
        while (isalpha((unsigned char)*s)) {
            if (n + 1 < cap) out[n++] = *s;
            s++;
        }
        if (n < 3) return false;
    }
    out[n] = '\0';
    *p = s;
    return true;
}

/* [+|-]hh[:mm[:ss]]; sign_west: POSIX offsets are positive west of UTC. */
static bool tz_offset_field(const char **p, int32_t *east_s, bool required)
{
    const char *s = *p;
    int sign = 1;
    if (*s == '+') s++;
    else if (*s == '-') { sign = -1; s++; }
    if (!isdigit((unsigned char)*s)) return !required && s == *p;
    int hh = 0, mm = 0, ss = 0, d = 0;
    while (isdigit((unsigned char)*s) && d < 3) { hh = hh * 10 + (*s - '0'); s++; d++; }
    if (hh > 24) return false;
    if (*s == ':') {
        s++;
        if (!isdigit((unsigned char)*s)) return false;
        mm = (*s++ - '0');
        if (isdigit((unsigned char)*s)) mm = mm * 10 + (*s++ - '0');
        if (mm > 59) return false;
        if (*s == ':') {
            s++;
            if (!isdigit((unsigned char)*s)) return false;
            ss = (*s++ - '0');
            if (isdigit((unsigned char)*s)) ss = ss * 10 + (*s++ - '0');
            if (ss > 59) return false;
        }
    }
    *east_s = -sign * (hh * 3600 + mm * 60 + ss);
    *p = s;
    return true;
}

static bool tz_num(const char **p, int maxdigits, int *out)
{
    const char *s = *p;
    int v = 0, d = 0;
    while (isdigit((unsigned char)*s) && d < maxdigits) { v = v * 10 + (*s - '0'); s++; d++; }
    if (!d) return false;
    *out = v;
    *p = s;
    return true;
}

static bool tz_rule(const char **p, nc_tz_rule_t *r)
{
    const char *s = *p;
    memset(r, 0, sizeof(*r));
    r->time_s = 2 * 3600;
    int a = 0, b = 0, c = 0;
    if (*s == 'M') {
        s++;
        if (!tz_num(&s, 2, &a) || *s != '.') return false;
        s++;
        if (!tz_num(&s, 1, &b) || *s != '.') return false;
        s++;
        if (!tz_num(&s, 1, &c)) return false;
        if (a < 1 || a > 12 || b < 1 || b > 5 || c > 6) return false;
        r->kind = 0; r->month = (uint16_t)a; r->week = (uint16_t)b; r->day = (uint16_t)c;
    } else if (*s == 'J') {
        s++;
        if (!tz_num(&s, 3, &a) || a < 1 || a > 365) return false;
        r->kind = 1; r->day = (uint16_t)a;
    } else {
        if (!tz_num(&s, 3, &a) || a > 365) return false;
        r->kind = 2; r->day = (uint16_t)a;
    }
    if (*s == '/') {
        s++;
        int sign = 1;
        if (*s == '+') s++;
        else if (*s == '-') { sign = -1; s++; }
        int hh = 0;
        if (!tz_num(&s, 3, &hh)) return false;
        int mm = 0, ss = 0;
        if (*s == ':') {
            s++;
            const char *q = s;
            if (!tz_num(&s, 2, &mm) || s - q != 2) return false;
            if (*s == ':') {
                s++;
                q = s;
                if (!tz_num(&s, 2, &ss) || s - q != 2) return false;
            }
        }
        if (mm > 59 || ss > 59 || hh > 167) return false;
        r->time_s = sign * (hh * 3600 + mm * 60 + ss);
    }
    *p = s;
    return true;
}

bool nc_tz_parse(const char *s, nc_tz_t *out)
{
    if (!s || !out) return false;
    memset(out, 0, sizeof(*out));
    if (!*s) return false;
    if (!tz_name(&s, out->std_name, sizeof(out->std_name))) return false;
    if (!tz_offset_field(&s, &out->std_east, true)) return false;
    if (!*s) return true;
    if (!tz_name(&s, out->dst_name, sizeof(out->dst_name))) return false;
    out->has_dst = true;
    int32_t dst = 0;
    const char *before = s;
    if (!tz_offset_field(&s, &dst, false)) return false;
    out->dst_east = (s == before) ? out->std_east + 3600 : dst;
    if (*s != ',') return false;
    s++;
    if (!tz_rule(&s, &out->start) || *s != ',') return false;
    s++;
    if (!tz_rule(&s, &out->end) || *s != '\0') return false;
    return true;
}

/* ---- calendar helpers (proleptic Gregorian, days since 1970-01-01) ---- */

static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, int *m, int *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp + (mp < 10 ? 3 : -9));
    *y = yy + (*m <= 2);
}

static bool leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static int dow_of_days(int64_t days) /* 0 = Sunday */
{
    int w = (int)((days + 4) % 7);
    return w < 0 ? w + 7 : w;
}

/* UTC epoch seconds at which a rule takes effect in the given year (rule time is local, offset = local east). */
static int64_t rule_epoch(const nc_tz_rule_t *r, int64_t year, int32_t local_east)
{
    static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int64_t day_of_year = 0; /* 0-based */
    if (r->kind == 0) {
        int64_t first = days_from_civil(year, r->month, 1);
        int fdow = dow_of_days(first);
        int dom = 1 + ((int)r->day - fdow + 7) % 7 + ((int)r->week - 1) * 7;
        int dim = mdays[r->month - 1] + ((r->month == 2 && leap(year)) ? 1 : 0);
        while (dom > dim) dom -= 7;
        for (int m = 1; m < r->month; m++) day_of_year += mdays[m - 1] + ((m == 2 && leap(year)) ? 1 : 0);
        day_of_year += dom - 1;
    } else if (r->kind == 1) {
        day_of_year = r->day - 1;
        if (leap(year) && r->day >= 60) day_of_year++;
    } else {
        day_of_year = r->day;
    }
    int64_t days = days_from_civil(year, 1, 1) + day_of_year;
    return days * 86400 + r->time_s - local_east;
}

static bool in_dst(const nc_tz_t *tz, int64_t epoch)
{
    if (!tz->has_dst) return false;
    int64_t y;
    int m, d;
    civil_from_days(epoch / 86400 - (epoch % 86400 < 0 ? 1 : 0), &y, &m, &d);
    int64_t start = rule_epoch(&tz->start, y, tz->std_east);
    int64_t end = rule_epoch(&tz->end, y, tz->dst_east);
    if (start < end) return epoch >= start && epoch < end;
    return epoch >= start || epoch < end; /* southern hemisphere */
}

int32_t nc_tz_offset(const nc_tz_t *tz, int64_t epoch, const char **abbr)
{
    bool dst = in_dst(tz, epoch);
    if (abbr) *abbr = dst ? tz->dst_name : tz->std_name;
    return dst ? tz->dst_east : tz->std_east;
}

int64_t nc_tz_next_change(const nc_tz_t *tz, int64_t epoch)
{
    if (!tz || !tz->has_dst || tz->std_east == tz->dst_east) return 0;
    int64_t y;
    int m, d;
    civil_from_days(epoch / 86400 - (epoch % 86400 < 0 ? 1 : 0), &y, &m, &d);
    int64_t best = 0;
    for (int64_t yy = y - 1; yy <= y + 2; yy++) {
        /* in_dst() evaluates the rules for the UTC year, so include the UTC new year too. */
        int64_t cand[3] = {
            rule_epoch(&tz->start, yy, tz->std_east),
            rule_epoch(&tz->end, yy, tz->dst_east),
            days_from_civil(yy, 1, 1) * 86400
        };
        for (int i = 0; i < 3; i++) {
            int64_t t = cand[i];
            if (t <= epoch || (best && t >= best)) continue;
            if (nc_tz_offset(tz, t - 1, NULL) != nc_tz_offset(tz, t, NULL)) best = t;
        }
    }
    return best;
}

void nc_tz_format(const nc_tz_t *tz, int64_t epoch, char *out, size_t cap)
{
    if (!cap) return;
    const char *abbr = "UTC";
    int32_t off = tz ? nc_tz_offset(tz, epoch, &abbr) : 0;
    int64_t local = epoch + off;
    int64_t days = local / 86400;
    int64_t secs = local % 86400;
    if (secs < 0) { secs += 86400; days--; }
    int64_t y;
    int m, d;
    civil_from_days(days, &y, &m, &d);
    snprintf(out, cap, "%04lld-%02d-%02d %02d:%02d:%02d %s",
             (long long)y, m, d, (int)(secs / 3600), (int)((secs / 60) % 60), (int)(secs % 60), abbr);
}

/* ======================= Time settings ======================= */

void nc_time_defaults(nc_time_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->ntp1, sizeof(c->ntp1), "pool.ntp.org");
    snprintf(c->zone, sizeof(c->zone), "UTC");
    snprintf(c->tz, sizeof(c->tz), "UTC0");
}

const char *nc_time_validate(const nc_time_cfg_t *c)
{
    nc_tz_t tz;
    if (!c->ntp1[0]) return "NTP server is required";
    if (!nc_valid_ntp_server(c->ntp1)) return "NTP server is not a valid hostname or IPv4 address";
    if (!nc_valid_ntp_server(c->ntp2)) return "Second NTP server is not a valid hostname or IPv4 address";
    if (!c->zone[0] || strlen(c->zone) >= sizeof(c->zone)) return "Time zone name is missing or too long";
    for (const char *p = c->zone; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        if (!(isalnum(ch) || ch == '/' || ch == '_' || ch == '-' || ch == '+')) return "Time zone name has invalid characters";
    }
    if (!nc_tz_parse(c->tz, &tz)) return "Time zone rule is not a valid POSIX TZ string";
    return NULL;
}
