/* Costean OS B30: automatic pool failover and stable return to primary. */
#include "pool_failover.h"
#include <math.h>
#include <string.h>
#include <stdio.h>

const char *pf_name(int pool) { return pool == PF_BACKUP ? "backup" : "primary"; }

const char *pf_state_name(pf_state_t s)
{
    switch (s) {
        case PF_ST_DISABLED: return "disabled";
        case PF_ST_PROBING: return "probing";
        case PF_ST_CONNECTED: return "connected";
        default: return "down";
    }
}

const char *pf_fail_text(pf_fail_t why)
{
    switch (why) {
        case PF_FAIL_AUTH: return "authorization rejected";
        case PF_FAIL_DROP: return "connection lost";
        case PF_FAIL_HANDSHAKE: return "handshake timed out";
        case PF_FAIL_NO_WORK: return "no work received for 75 s";
        default: return "connection failed";
    }
}

uint32_t pf_backoff_s(uint32_t round)
{
    if (round <= 1) return 5;
    if (round >= 5) return PF_MAX_BACKOFF_S;
    uint32_t s = 5U << (round - 1);
    return s > PF_MAX_BACKOFF_S ? PF_MAX_BACKOFF_S : s;
}

void pf_reconfigure(pool_failover_t *f, bool primary_enabled, bool backup_enabled, int64_t now_ms)
{
    f->primary_enabled = primary_enabled;
    f->backup_enabled = backup_enabled;
    f->active = (!primary_enabled && backup_enabled) ? PF_BACKUP : PF_PRIMARY;
    f->state[PF_PRIMARY] = primary_enabled ? (f->active == PF_PRIMARY ? PF_ST_PROBING : PF_ST_DOWN) : PF_ST_DISABLED;
    f->state[PF_BACKUP] = backup_enabled ? PF_ST_PROBING : PF_ST_DISABLED;
    f->failures = 0;
    f->outage_rounds = 0;
    f->outage = false;
    f->session_working = false;
    f->working_since_ms = 0;
    f->good_probes = 0;
    f->probe_inflight = false;
    f->return_pending = false;
    f->next_probe_ms = now_ms + PF_PROBE_INTERVAL_S * 1000LL;
    memset(f->errors, 0, sizeof(f->errors));
    f->failed_mask = 0;
}

void pf_init(pool_failover_t *f, bool primary_enabled, bool backup_enabled, int64_t now_ms)
{
    memset(f, 0, sizeof(*f));
    pf_reconfigure(f, primary_enabled, backup_enabled, now_ms);
}

static void switch_to(pool_failover_t *f, int to, int64_t now_ms, int64_t unix_s)
{
    if (f->active == to) return;
    f->active = to;
    f->switch_count++;
    f->last_switch_ms = now_ms;
    f->last_switch_unix = unix_s;
    f->failures = 0;
    f->session_working = false;
    f->good_probes = 0;
    f->probe_inflight = false;
    f->return_pending = false;
    f->next_probe_ms = now_ms + PF_PROBE_INTERVAL_S * 1000LL;
}

void pf_connecting(pool_failover_t *f)
{
    int p = f->active;
    /* Keep a failed pool marked down during an outage until it actually responds. */
    if (!f->outage) f->state[p] = PF_ST_PROBING;
    f->session_working = false;
}

void pf_authorized(pool_failover_t *f)
{
    f->state[f->active] = PF_ST_CONNECTED;
}

void pf_working(pool_failover_t *f, int64_t now_ms)
{
    int p = f->active;
    f->state[p] = PF_ST_CONNECTED;
    f->errors[p][0] = '\0';
    if (!f->session_working) {
        f->session_working = true;
        f->working_since_ms = now_ms;
    }
    f->outage = false;
    if (now_ms - f->working_since_ms >= PF_STABLE_SESSION_S * 1000LL) {
        f->failures = 0;
        f->outage_rounds = 0;
        f->failed_mask = 0;
    }
}

uint32_t pf_failed(pool_failover_t *f, pf_fail_t why, int64_t now_ms, int64_t unix_s)
{
    int p = f->active;
    if (f->session_working) {
        int64_t lasted = now_ms - f->working_since_ms;
        if (lasted >= PF_STABLE_SESSION_S * 1000LL) {
            f->failures = 0;
            f->outage_rounds = 0;
            f->failed_mask = 0;
        }
    }
    f->session_working = false;
    f->state[p] = PF_ST_DOWN;
    snprintf(f->errors[p], sizeof(f->errors[p]), "%s", pf_fail_text(why));
    f->failures++;
    f->failed_mask |= (uint8_t)(1U << p);

    int to = p == PF_PRIMARY ? PF_BACKUP : PF_PRIMARY;
    bool other = to == PF_PRIMARY ? f->primary_enabled : f->backup_enabled;
    if (!other) {
        f->outage = true;
        if (f->outage_rounds < UINT32_MAX) f->outage_rounds++;
        return pf_backoff_s(f->outage_rounds) * 1000U;
    }

    if (!f->outage) {
        /* Brief connection loss gets one quick retry; a silent pool or rejected login does not. */
        if (f->failures < 2 && why != PF_FAIL_NO_WORK && why != PF_FAIL_AUTH)
            return PF_RETRY_S * 1000U;

        bool other_failed = (f->failed_mask & (1U << to)) != 0 || f->outage_rounds > 0;
        if (!other_failed) {
            if (p == PF_PRIMARY) f->failover_count++;
            switch_to(f, to, now_ms, unix_s);
            return 0;
        }
        if (p == PF_PRIMARY) f->failover_count++;
        f->outage = true;
    }

    /* No pool is supplying work: alternate pools and back off between attempts. */
    if (f->outage_rounds < UINT32_MAX) f->outage_rounds++;
    switch_to(f, to, now_ms, unix_s);
    return pf_backoff_s((f->outage_rounds + 1) / 2) * 1000U;
}

bool pf_probe_due(const pool_failover_t *f, int64_t now_ms)
{
    return f->active == PF_BACKUP && f->primary_enabled && f->backup_enabled &&
           f->session_working && !f->outage && !f->probe_inflight &&
           !f->return_pending && now_ms >= f->next_probe_ms;
}

void pf_probe_begin(pool_failover_t *f, int64_t now_ms)
{
    f->probe_inflight = true;
    f->state[PF_PRIMARY] = PF_ST_PROBING;
    f->next_probe_ms = now_ms + PF_PROBE_INTERVAL_S * 1000LL;
}

void pf_probe_end(pool_failover_t *f, bool ok, const char *error)
{
    f->probe_inflight = false;
    if (f->active != PF_BACKUP) return;
    if (ok) {
        f->good_probes++;
        f->errors[PF_PRIMARY][0] = '\0';
        /* It is reachable, but not yet the pool supplying the miners. */
        f->state[PF_PRIMARY] = PF_ST_PROBING;
        if (f->good_probes >= PF_PROBES_REQUIRED) f->return_pending = true;
    } else {
        f->good_probes = 0;
        f->return_pending = false;
        f->state[PF_PRIMARY] = PF_ST_DOWN;
        snprintf(f->errors[PF_PRIMARY], sizeof(f->errors[PF_PRIMARY]), "%s", error ? error : "probe failed");
    }
}

void pf_return_primary(pool_failover_t *f, int64_t now_ms, int64_t unix_s)
{
    if (f->active != PF_BACKUP || !f->return_pending) return;
    f->state[PF_BACKUP] = f->backup_enabled ? PF_ST_PROBING : PF_ST_DISABLED;
    f->errors[PF_BACKUP][0] = '\0';
    switch_to(f, PF_PRIMARY, now_ms, unix_s);
    f->failures = 0;
    f->outage = false;
    f->outage_rounds = 0;
    f->failed_mask = 0;
}

static bool alnum(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

bool pf_valid_host(const char *host)
{
    if (!host) return false;
    size_t n = strlen(host);
    if (n == 0 || n > 127) return false;
    size_t label = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)host[i];
        if (c == '.') {
            if (label == 0 || host[i - 1] == '-') return false;
            label = 0;
        } else if (alnum(c) || c == '-' || c == '_') {
            if (label == 0 && c == '-') return false;
            if (++label > 63) return false;
        } else return false;
    }
    return label > 0 && host[n - 1] != '-';
}

bool pf_valid_port(double port)
{
    return isfinite(port) && port >= 1 && port <= 65535 && floor(port) == port;
}

bool pf_valid_credential(const char *s, size_t capacity, bool is_password)
{
    if (!s || strlen(s) >= capacity) return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return false;
        if (!is_password && (*p == ' ')) return false;
    }
    return true;
}
