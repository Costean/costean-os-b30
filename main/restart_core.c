#include "restart_core.h"
#include <string.h>

#define RR_MAGIC 0xB3085252u
#define RR_HEAD offsetof(rr_report_t, logs)

uint32_t rr_checksum(const rr_report_t *r)
{
    const uint8_t *p = (const uint8_t *)r;
    uint32_t h = 2166136261u;
    size_t len = (size_t)((const uint8_t *)&r->check - p);
    for (size_t i = 0; i < len; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

void rr_seal(rr_report_t *r)
{
    r->magic = RR_MAGIC;
    r->version = 1;
    r->check = rr_checksum(r);
}

bool rr_valid(const rr_report_t *r)
{
    return r && r->magic == RR_MAGIC && r->version == 1 && r->check == rr_checksum(r) &&
           r->log_len < RR_LOG_CAP && r->logs[r->log_len] == '\0' && r->panic_bt_n <= 8 &&
           memchr(r->reason, 0, sizeof(r->reason)) && memchr(r->pool, 0, sizeof(r->pool));
}

void rr_history_push(rr_history_t *h, const rr_report_t *r)
{
    if (!h || !r) return;
    if (h->count > RR_KEEP) h->count = 0;
    /* Callers use a separate report; support self insertion too. */
    if (h->count > 0 && r == &h->r[0]) return;
    for (int i = RR_KEEP - 1; i > 0; i--) h->r[i] = h->r[i - 1];
    h->r[0] = *r;
    if (h->count < RR_KEEP) h->count++;
}

/* Store only the used part of the log buffer to save space in the 24 KB NVS partition. */
size_t rr_serialize(const rr_report_t *r, uint8_t *out, size_t cap)
{
    if (!r || !out || r->log_len >= RR_LOG_CAP) return 0;
    size_t n = RR_HEAD + r->log_len + sizeof(r->check);
    if (cap < n) return 0;
    memcpy(out, r, RR_HEAD);
    memcpy(out + RR_HEAD, r->logs, r->log_len);
    memcpy(out + RR_HEAD + r->log_len, &r->check, sizeof(r->check));
    return n;
}

bool rr_deserialize(const uint8_t *in, size_t len, rr_report_t *out)
{
    if (!in || !out || len < RR_HEAD + sizeof(uint32_t)) return false;
    uint16_t log_len;
    memcpy(&log_len, in + offsetof(rr_report_t, log_len), sizeof(log_len));
    if (log_len >= RR_LOG_CAP || len != RR_HEAD + log_len + sizeof(uint32_t)) return false;
    memset(out, 0, sizeof(*out));
    memcpy(out, in, RR_HEAD);
    memcpy(out->logs, in + RR_HEAD, log_len);
    memcpy(&out->check, in + RR_HEAD + log_len, sizeof(out->check));
    return rr_valid(out);
}

/* History: one count byte, then repeated [uint16 length][serialized report]. */
size_t rr_history_serialize(const rr_history_t *h, uint8_t *out, size_t cap)
{
    if (!h || !out || cap < 1 || h->count > RR_KEEP) return 0;
    out[0] = h->count;
    size_t pos = 1;
    for (int i = 0; i < h->count; i++) {
        if (cap - pos < 2) return 0;
        size_t n = rr_serialize(&h->r[i], out + pos + 2, cap - pos - 2);
        if (!n) return 0;
        uint16_t v = (uint16_t)n;
        memcpy(out + pos, &v, 2);
        pos += 2 + n;
    }
    return pos;
}

bool rr_history_deserialize(const uint8_t *in, size_t len, rr_history_t *out)
{
    if (!in || !out || len < 1) return false;
    memset(out, 0, sizeof(*out));
    if (in[0] > RR_KEEP) return false;
    size_t pos = 1;
    for (int i = 0; i < in[0]; i++) {
        uint16_t n;
        if (len - pos < 2) goto bad;
        memcpy(&n, in + pos, 2);
        pos += 2;
        if (len - pos < n || !rr_deserialize(in + pos, n, &out->r[i])) goto bad;
        pos += n;
        out->count++;
    }
    if (pos != len) goto bad;
    return true;
bad:
    memset(out, 0, sizeof(*out));
    return false;
}

size_t rr_tail_logs(const char *in, size_t len, char *out, size_t cap)
{
    if (!out || !cap) return 0;
    out[0] = '\0';
    if (!in || !len) return 0;
    size_t end = len;
    if (in[end - 1] == '\n') end--;
    size_t start = end;
    int lines = 1;
    while (start > 0) {
        if (in[start - 1] == '\n') {
            if (lines == 20) break;
            lines++;
        }
        start--;
    }
    if (len - start >= cap) {
        size_t cut = len - (cap - 1);
        /* Drop a partial line if a later complete line exists. */
        start = cut;
        if (in[cut - 1] != '\n') {
            while (start < len && in[start] != '\n') start++;
            if (start + 1 < len) start++;
            else start = cut;
        }
    }
    size_t n = len - start;
    memcpy(out, in + start, n);
    out[n] = '\0';
    return n;
}
