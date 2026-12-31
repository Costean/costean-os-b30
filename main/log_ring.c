#include "log_ring.h"
#include "ansi_strip.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>
#ifndef COSTEAN_HOST_TEST
#include "esp_attr.h"
#endif

#define LOG_RING_SIZE 16384
static char ring_at(size_t idx);

static char s_ring[LOG_RING_SIZE];
static size_t s_head = 0;
static size_t s_len = 0;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig_vprintf = NULL;

#ifndef COSTEAN_HOST_TEST
/* mirror of the newest log bytes in RTC no-init memory, so the tail of the previous
 * boot's log survives a soft reboot and is shown above a restart marker. */
#define PREV_LOG_CAP 3072
#define PREV_LOG_MAGIC 0xB305A0C5u
typedef struct {
    uint32_t magic;
    uint32_t len;
    uint32_t check;
    char data[PREV_LOG_CAP];
} prev_log_t;
static RTC_NOINIT_ATTR prev_log_t s_prev;
static bool s_prev_active = false;

static uint32_t prev_check(const prev_log_t *p)
{
    uint32_t h = 2166136261u ^ p->len;
    for (uint32_t i = 0; i < p->len && i < PREV_LOG_CAP; i++) h = (h ^ (uint8_t)p->data[i]) * 16777619u;
    return h;
}

static void prev_mirror(const char *data, size_t n)
{
    if (!s_prev_active) return;
    if (n >= PREV_LOG_CAP) {
        memcpy(s_prev.data, data + n - PREV_LOG_CAP, PREV_LOG_CAP);
        s_prev.len = PREV_LOG_CAP;
    } else {
        if (s_prev.len + n > PREV_LOG_CAP) {
            size_t drop = s_prev.len + n - PREV_LOG_CAP;
            memmove(s_prev.data, s_prev.data + drop, s_prev.len - drop);
            s_prev.len -= drop;
        }
        memcpy(s_prev.data + s_prev.len, data, n);
        s_prev.len += n;
    }
    s_prev.magic = PREV_LOG_MAGIC;
    s_prev.check = prev_check(&s_prev);
}
#endif

static void ring_append_nolock(const char *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_ring[s_head] = data[i];
        s_head = (s_head + 1) % LOG_RING_SIZE;
        if (s_len < LOG_RING_SIZE) s_len++;
    }
}

static void ring_append(const char *data, size_t n)
{
    portENTER_CRITICAL(&s_mux);
    ring_append_nolock(data, n);
#ifndef COSTEAN_HOST_TEST
    prev_mirror(data, n);
#endif
    portEXIT_CRITICAL(&s_mux);
}

static int ring_vprintf(const char *fmt, va_list args)
{
    char line[384];
    char prefixed[432];
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);

    if (n > 0) {
        size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
        len = ansi_strip(line, len);
        time_t now = time(NULL);
        struct tm tm_now;
        int pn;
        if (now > 1700000000) {
            localtime_r(&now, &tm_now);
            pn = snprintf(prefixed, sizeof(prefixed), "[%02d:%02d:%02d] %.*s",
                          tm_now.tm_hour, tm_now.tm_min, tm_now.tm_sec, (int)len, line);
        } else {
            int64_t up_s = esp_timer_get_time() / 1000000LL;
            pn = snprintf(prefixed, sizeof(prefixed), "[+%05lld.%01lld] %.*s",
                          (long long)up_s, (long long)((esp_timer_get_time() / 100000LL) % 10),
                          (int)len, line);
        }
        if (pn > 0) {
            size_t plen = (size_t)pn < sizeof(prefixed) ? (size_t)pn : sizeof(prefixed) - 1;
            ring_append(prefixed, plen);
        }
    }
    if (s_orig_vprintf) {
        return s_orig_vprintf(fmt, args);
    }
    return n;
}

void log_ring_init(void)
{
#ifndef COSTEAN_HOST_TEST
    if (s_prev.magic == PREV_LOG_MAGIC && s_prev.len <= PREV_LOG_CAP && s_prev.check == prev_check(&s_prev) && s_prev.len > 0) {
        /* Drop a partial first line left by the tail cut. */
        size_t start = 0;
        if (s_prev.len == PREV_LOG_CAP) {
            while (start < s_prev.len && s_prev.data[start] != '\n') start++;
            if (start < s_prev.len) start++;
        }
        portENTER_CRITICAL(&s_mux);
        ring_append_nolock(s_prev.data + start, s_prev.len - start);
        if (s_len && ring_at(s_len - 1) != '\n') ring_append_nolock("\n", 1);
        ring_append_nolock("--- SYSTEM RESTART ---\n", 23);
        portEXIT_CRITICAL(&s_mux);
    }
    s_prev.magic = 0;
    s_prev.len = 0;
    s_prev_active = true;
#endif
    s_orig_vprintf = esp_log_set_vprintf(ring_vprintf);
}

size_t log_ring_copy(char *out_buf, size_t out_cap)
{
    if (!out_buf || out_cap == 0) return 0;
    portENTER_CRITICAL(&s_mux);
    size_t to_copy = s_len < (out_cap - 1) ? s_len : (out_cap - 1);
    size_t start = (s_head + LOG_RING_SIZE - to_copy) % LOG_RING_SIZE;
    for (size_t i = 0; i < to_copy; i++) {
        out_buf[i] = s_ring[(start + i) % LOG_RING_SIZE];
    }
    out_buf[to_copy] = '\0';
    portEXIT_CRITICAL(&s_mux);
    return ansi_strip(out_buf, to_copy);
}

void log_ring_clear(void)
{
    portENTER_CRITICAL(&s_mux);
    s_head = 0;
    s_len = 0;
    portEXIT_CRITICAL(&s_mux);
}

static char ring_at(size_t idx)
{
    /* idx 0 = oldest byte */
    size_t start = (s_head + LOG_RING_SIZE - s_len) % LOG_RING_SIZE;
    return s_ring[(start + idx) % LOG_RING_SIZE];
}

static char ansi_ring_get(const void *ctx, size_t idx)
{
    (void)ctx;
    return ring_at(idx);
}

static bool line_matches(const char *line, const char *const *kw, size_t n)
{
    if (n == 0) return true;
    for (size_t i = 0; i < n; i++) {
        if (kw[i] && strstr(line, kw[i])) return true;
    }
    return false;
}

size_t log_ring_recent_events(char *out_buf, size_t out_cap, size_t max_lines,
                             const char *const *keywords, size_t keyword_count)
{
    if (!out_buf || out_cap == 0 || max_lines == 0) return 0;
    enum { MAX_KEEP = 8, LINE_CAP = 200 };
    if (max_lines > MAX_KEEP) max_lines = MAX_KEEP;
    char keep[MAX_KEEP][LINE_CAP];
    size_t kept = 0;
    char line[LINE_CAP];
    size_t ll = 0;

    portENTER_CRITICAL(&s_mux);
    for (size_t i = 0; i <= s_len; i++) {
        if (i < s_len) {
            size_t skip = ansi_sequence_len(ansi_ring_get, NULL, s_len, i);
            if (skip) {
                i += skip - 1;
                continue;
            }
        }
        char ch = (i < s_len) ? ring_at(i) : '\n';
        if (ch == '\n') {
            line[ll] = '\0';
            if (ll > 0 && line_matches(line, keywords, keyword_count)) {
                if (kept == max_lines) {
                    memmove(keep[0], keep[1], (MAX_KEEP - 1) * LINE_CAP);
                    kept--;
                }
                memcpy(keep[kept++], line, ll + 1);
            }
            ll = 0;
        } else if (ch != '\r' && ll < LINE_CAP - 1) {
            line[ll++] = ch;
        }
    }
    portEXIT_CRITICAL(&s_mux);

    size_t w = 0;
    for (size_t i = 0; i < kept; i++) {
        size_t n = strlen(keep[i]);
        if (w + n + 2 > out_cap) break;
        memcpy(out_buf + w, keep[i], n);
        w += n;
        out_buf[w++] = '\n';
    }
    out_buf[w] = '\0';
    return w;
}
