#include "discord_core.h"
#include <stdio.h>
#include <string.h>

static const char *const prefixes[] = {
    "https://discord.com/api/webhooks/",
    "https://discordapp.com/api/webhooks/",
    "https://ptb.discord.com/api/webhooks/",
    "https://canary.discord.com/api/webhooks/",
    "https://discord.com/api/v10/webhooks/",
};

/* Only exact Discord HTTPS webhook addresses are accepted. */
bool discord_core_webhook_ok(const char *url)
{
    if (!url) return false;
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        size_t n = strlen(prefixes[i]);
        if (strncmp(url, prefixes[i], n) != 0) continue;
        const char *id = url + n;
        const char *p = id;
        while (*p >= '0' && *p <= '9') p++;
        if (p == id || *p != '/') return false;
        const char *tok = ++p;
        for (; *p; p++) {
            char c = *p;
            bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                      (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
            if (!ok) return false;
        }
        return p != tok;
    }
    return false;
}

void discord_core_mask(const char *url, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!url || !url[0]) return;
    if (!discord_core_webhook_ok(url)) {
        snprintf(out, cap, "configured");
        return;
    }
    const char *last = strrchr(url, '/');
    size_t prefix = (size_t)(last - url + 1);
    if (prefix + 5 > cap) {
        snprintf(out, cap, "https://***/****");
        return;
    }
    memcpy(out, url, prefix);
    memcpy(out + prefix, "****", 5);
}

size_t discord_core_payload(const char *message, char *out, size_t cap)
{
    if (!out || cap < 16) return 0;
    size_t o = 0;
    const char *head = "{\"content\":\"";
    size_t hn = strlen(head);
    if (hn + 3 >= cap) return 0;
    memcpy(out, head, hn);
    o = hn;
    for (size_t i = 0; message && message[i]; i++) {
        unsigned char c = (unsigned char)message[i];
        char esc[3];
        size_t n = 0;
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; n = 2; }
        else if (c == '\n') { esc[0] = '\\'; esc[1] = 'n'; n = 2; }
        else if (c == '\r') { esc[0] = '\\'; esc[1] = 'r'; n = 2; }
        else if (c < 0x20) continue;
        else { esc[0] = (char)c; n = 1; }
        if (o + n + 3 >= cap) break;
        memcpy(out + o, esc, n);
        o += n;
    }
    out[o++] = '"';
    out[o++] = '}';
    out[o] = '\0';
    return o;
}

void discord_rate_init(discord_rate_t *r, int64_t min_interval_ms)
{
    r->last_send_ms = 0;
    r->min_interval_ms = min_interval_ms > 0 ? min_interval_ms : 2000;
    r->sent = false;
}

int64_t discord_rate_wait_ms(const discord_rate_t *r, int64_t now_ms)
{
    if (!r->sent) return 0;
    int64_t due = r->last_send_ms + r->min_interval_ms;
    return now_ms >= due ? 0 : due - now_ms;
}

void discord_rate_mark(discord_rate_t *r, int64_t now_ms)
{
    r->last_send_ms = now_ms;
    r->sent = true;
}

static void queue_remove(dc_queue_t *q, int idx)
{
    for (int i = idx + 1; i < q->count; i++) q->items[i - 1] = q->items[i];
    q->count--;
}

dc_push_t discord_queue_push(dc_queue_t *q, const dc_msg_t *m, bool front, dc_overflow_t *spare)
{
    bool block = m->kind == DC_BLOCK;
    if (q->count >= DC_QLEN || (q->overflow_head && !front)) {
        if (!block) return DC_PUSH_REJECTED;
        if (q->count >= DC_QLEN) {
            int victim = -1;
            /* Drop the oldest status or best-difficulty alert first. */
            for (int i = 0; i < q->count; i++) {
                if (q->items[i].kind == DC_STATUS || q->items[i].kind == DC_BEST) { victim = i; break; }
            }
            if (victim < 0) {
                for (int i = 0; i < q->count; i++) {
                    if (q->items[i].kind != DC_BLOCK) { victim = i; break; }
                }
            }
            if (victim >= 0) {
                queue_remove(q, victim);
            } else if (front && !spare) {
                return DC_PUSH_NEED_OVERFLOW;
            } else {
                if (!spare) return DC_PUSH_NEED_OVERFLOW;
                if (front) {
                    /* Move the newest queued block into overflow so the retried block goes first. */
                    spare->msg = q->items[q->count - 1];
                    q->count--;
                    spare->next = q->overflow_head;
                    q->overflow_head = spare;
                    if (!q->overflow_tail) q->overflow_tail = spare;
                } else {
                    spare->msg = *m;
                    spare->next = NULL;
                    if (q->overflow_tail) q->overflow_tail->next = spare;
                    else q->overflow_head = spare;
                    q->overflow_tail = spare;
                    return DC_PUSH_OK;
                }
            }
        } else {
            /* Space exists but overflow is waiting only transiently; keep ordering by
             * moving the oldest overflow message into the queue first. */
        }
    }
    if (front) {
        for (int i = q->count; i > 0; i--) q->items[i] = q->items[i - 1];
        q->items[0] = *m;
    } else {
        q->items[q->count] = *m;
    }
    q->count++;
    return DC_PUSH_OK;
}

bool discord_queue_pop(dc_queue_t *q, dc_msg_t *out, dc_overflow_t **freed)
{
    *freed = NULL;
    if (!q->count) return false;
    *out = q->items[0];
    queue_remove(q, 0);
    if (q->overflow_head) {
        dc_overflow_t *o = q->overflow_head;
        q->items[q->count++] = o->msg;
        q->overflow_head = o->next;
        if (!q->overflow_head) q->overflow_tail = NULL;
        *freed = o;
    }
    return true;
}
