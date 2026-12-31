#include "block_core.h"
#include "block_found.h"
#include "discord_core.h"
#include "discord_alerts.h"
#include "restart_core.h"
#include "event_log.h"
#include "lcd_block.h"
#include "nvs.h"
#include "cJSON.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, writes, events, block_alerts;
static bool have_saved;
static uint32_t saved;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

esp_err_t nvs_open(const char *ns, int mode, nvs_handle_t *h) { (void)ns; (void)mode; *h = 1; return ESP_OK; }
esp_err_t nvs_set_u32(nvs_handle_t h, const char *key, uint32_t v)
{ (void)h; CHECK(strcmp(key, "blk_life") == 0); saved = v; have_saved = true; writes++; return ESP_OK; }
esp_err_t nvs_get_u32(nvs_handle_t h, const char *key, uint32_t *v)
{ (void)h; (void)key; if (!have_saved) return 1; *v = saved; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
void event_log_record(event_sev_t sev, event_cat_t cat, const char *fmt, ...)
{ (void)sev; (void)cat; (void)fmt; events++; }
void discord_alerts_notify_block(double diff, double network_diff, const char *pool)
{ (void)diff; (void)network_diff; (void)pool; block_alerts++; }

static void test_blocks(void)
{
    block_found_init();
    CHECK(block_found_lifetime() == 0);
    CHECK(block_core_is_candidate(1000, 1000));
    CHECK(block_core_is_candidate(1001, 1000));
    CHECK(!block_core_is_candidate(999.999, 1000));
    CHECK(!block_core_is_candidate(1000, 0));
    CHECK(!block_core_is_candidate(0, 1000));
    CHECK(!block_core_is_candidate(-1, 1000));
    CHECK(!block_core_is_candidate(NAN, 1000));
    CHECK(!block_core_is_candidate(1000, NAN));
    CHECK(!block_core_is_candidate(INFINITY, 1000));

    block_found_note(999, 1000, "public-pool.io", "V1");
    CHECK(block_found_lifetime() == 0 && !block_found_banner());
    CHECK(writes == 0 && events == 0 && block_alerts == 0);

    bool test = false;
    double d = 0, n = 0;
    int64_t ep = 0;
    char pool[80];
    CHECK(block_found_test(30));
    CHECK(block_found_screen_due(1000000, &test, &d, &n, &ep, pool, sizeof(pool)));
    CHECK(test && strcmp(pool, "TEST") == 0);
    CHECK(!block_found_screen_due(31000000, NULL, NULL, NULL, NULL, NULL, 0));
    CHECK(block_found_test(120));
    block_found_dismiss();
    CHECK(!block_found_screen_due(32000000, NULL, NULL, NULL, NULL, NULL, 0));
    CHECK(block_found_lifetime() == 0 && !block_found_banner());
    CHECK(writes == 0 && events == 0 && block_alerts == 0);
    CHECK(block_core_clamp_test_s(1) == 5 && block_core_clamp_test_s(500) == 120);

    block_found_note(1000, 1000, "public-pool.io", "V1");
    CHECK(block_found_lifetime() == 1 && block_found_banner());
    CHECK(saved == 1 && writes == 1 && events == 1 && block_alerts == 1);
    CHECK(!block_found_test(30));
    CHECK(block_found_screen_due(40000000, &test, &d, &n, &ep, pool, sizeof(pool)));
    CHECK(!test && d == 1000 && n == 1000);
    CHECK(block_found_screen_due(4000000000LL, NULL, NULL, NULL, NULL, NULL, 0));
    block_found_note(2000, 1000, "public-pool.io", "V2");
    CHECK(block_found_lifetime() == 2 && saved == 2 && block_alerts == 2);
    block_found_dismiss();
    CHECK(!block_found_banner() && block_found_lifetime() == 2 && saved == 2);
    CHECK(!block_found_screen_due(4000000001LL, NULL, NULL, NULL, NULL, NULL, 0));
    block_found_init();
    CHECK(block_found_lifetime() == 2);

}

static void check_payload(const char *message, const char *expected)
{
    char out[512];
    size_t n = discord_core_payload(message, out, sizeof(out));
    CHECK(n == strlen(out));
    cJSON *j = cJSON_Parse(out);
    CHECK(j != NULL);
    cJSON *c = cJSON_GetObjectItem(j, "content");
    CHECK(cJSON_IsString(c));
    CHECK(strncmp(c->valuestring, expected, strlen(expected)) == 0);
    if (expected[0]) CHECK(strncmp(message, c->valuestring, strlen(c->valuestring)) == 0);
    cJSON_Delete(j);
}

static dc_msg_t msg(int id, dc_kind_t kind)
{
    dc_msg_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.text, sizeof(m.text), "%d", id);
    m.kind = kind;
    return m;
}
static dc_push_t push(dc_queue_t *q, int id, dc_kind_t kind)
{
    dc_msg_t m = msg(id, kind);
    return discord_queue_push(q, &m, false, NULL);
}
static void expect_pop(dc_queue_t *q, int id, dc_kind_t kind)
{
    dc_msg_t m;
    dc_overflow_t *freed = NULL;
    CHECK(discord_queue_pop(q, &m, &freed));
    CHECK(atoi(m.text) == id && m.kind == kind);
    free(freed);
}

static void test_discord(void)
{
    char out[192];
    const char *text = "Block \"found\"\\n\nline\r\ttab";
    size_t n = discord_core_payload(text, out, sizeof(out));
    CHECK(n > 0);
    cJSON *j = cJSON_Parse(out);
    CHECK(j && strcmp(cJSON_GetObjectItem(j, "content")->valuestring, "Block \"found\"\\n\nline\rtab") == 0);
    cJSON_Delete(j);
    check_payload("Costean OS: BLOCK FOUND", "Costean OS: BLOCK FOUND");
    check_payload(NULL, "");
    CHECK(discord_core_payload("x", NULL, 10) == 0);
    CHECK(discord_core_payload("x", out, 4) == 0);
    for (size_t cap = 16; cap < 40; cap++) {
        char small[40];
        memset(small, 'Z', sizeof(small));
        size_t len = discord_core_payload("\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"\"", small, cap);
        CHECK(len < cap && small[len] == '\0');
        cJSON *t = cJSON_Parse(small);
        CHECK(t != NULL);
        cJSON_Delete(t);
        if (cap < sizeof(small)) CHECK(small[cap] == 'Z');
    }

    const char *url = "https://discord.com/api/webhooks/123456789/FakeSecret_Token-01";
    CHECK(discord_core_webhook_ok(url));
    CHECK(discord_core_webhook_ok("https://discordapp.com/api/webhooks/1/abc"));
    CHECK(!discord_core_webhook_ok(NULL));
    CHECK(!discord_core_webhook_ok("http://discord.com/api/webhooks/1/abc"));
    CHECK(!discord_core_webhook_ok("https://example.org/discord.com/api/webhooks/1/abc"));
    CHECK(!discord_core_webhook_ok("https://discord.com.example.org/api/webhooks/1/abc"));
    CHECK(!discord_core_webhook_ok("https://discord.com/api/webhooks/1/"));
    CHECK(!discord_core_webhook_ok("https://discord.com/api/webhooks/1/abc/slack"));

    discord_core_mask(url, out, sizeof(out));
    CHECK(strcmp(out, "https://discord.com/api/webhooks/123456789/****") == 0);
    CHECK(strstr(out, "FakeSecret") == NULL);
    discord_core_mask("", out, sizeof(out));
    CHECK(out[0] == '\0');
    discord_core_mask(NULL, out, sizeof(out));
    CHECK(out[0] == '\0');
    discord_core_mask(url, out, 8);
    CHECK(strstr(out, "FakeSecret") == NULL && strlen(out) < 8);
    discord_core_mask("invalid FakeSecret", out, sizeof(out));
    CHECK(strstr(out, "FakeSecret") == NULL);

    discord_rate_t r;
    discord_rate_init(&r, 2000);
    CHECK(discord_rate_wait_ms(&r, 0) == 0);
    discord_rate_mark(&r, 0);
    CHECK(discord_rate_wait_ms(&r, 0) == 2000);
    CHECK(discord_rate_wait_ms(&r, 1999) == 1);
    CHECK(discord_rate_wait_ms(&r, 2000) == 0);
    CHECK(discord_rate_wait_ms(&r, 9000) == 0);
    discord_rate_init(&r, 0);
    CHECK(r.min_interval_ms == 2000);

    dc_queue_t *q = calloc(1, sizeof(*q));
    CHECK(q != NULL);
    /* Mixed queue: oldest block comes first; evict the oldest status/best alert. */
    CHECK(push(q, 0, DC_BLOCK) == DC_PUSH_OK);
    CHECK(push(q, 1, DC_OTHER) == DC_PUSH_OK);
    CHECK(push(q, 2, DC_BEST) == DC_PUSH_OK);
    CHECK(push(q, 3, DC_STATUS) == DC_PUSH_OK);
    for (int i = 4; i < 8; i++) CHECK(push(q, i, DC_BLOCK) == DC_PUSH_OK);
    CHECK(push(q, 90, DC_STATUS) == DC_PUSH_REJECTED);
    CHECK(q->count == DC_QLEN);
    CHECK(push(q, 8, DC_BLOCK) == DC_PUSH_OK);
    CHECK(push(q, 9, DC_BLOCK) == DC_PUSH_OK);
    CHECK(push(q, 10, DC_BLOCK) == DC_PUSH_OK);
    CHECK(q->count == DC_QLEN);
    expect_pop(q, 0, DC_BLOCK);
    for (int i = 4; i <= 10; i++) expect_pop(q, i, DC_BLOCK);
    dc_msg_t m;
    dc_overflow_t *freed = NULL;
    CHECK(!discord_queue_pop(q, &m, &freed));

    /* Oldest non-block is removed even if it is an overheat or offline alert. */
    CHECK(push(q, 20, DC_OTHER) == DC_PUSH_OK);
    CHECK(push(q, 21, DC_OTHER) == DC_PUSH_OK);
    for (int i = 22; i < 28; i++) CHECK(push(q, i, DC_BLOCK) == DC_PUSH_OK);
    CHECK(push(q, 28, DC_BLOCK) == DC_PUSH_OK);
    expect_pop(q, 21, DC_OTHER);
    for (int i = 22; i <= 28; i++) expect_pop(q, i, DC_BLOCK);

    /* All blocks: retain every block, including a retried one. */
    for (int i = 30; i < 38; i++) CHECK(push(q, i, DC_BLOCK) == DC_PUSH_OK);
    CHECK(push(q, 38, DC_BLOCK) == DC_PUSH_NEED_OVERFLOW);
    dc_overflow_t *o = calloc(1, sizeof(*o));
    CHECK(o != NULL);
    m = msg(38, DC_BLOCK);
    CHECK(discord_queue_push(q, &m, false, o) == DC_PUSH_OK);
    o = calloc(1, sizeof(*o));
    CHECK(o != NULL);
    m = msg(29, DC_BLOCK);
    CHECK(discord_queue_push(q, &m, true, o) == DC_PUSH_OK);
    for (int i = 29; i <= 38; i++) expect_pop(q, i, DC_BLOCK);
    CHECK(!discord_queue_pop(q, &m, &freed));
    CHECK(q->count == 0 && q->overflow_head == NULL);
    free(q);
}

static void make_report(rr_report_t *r, uint32_t id, const char *logs)
{
    memset(r, 0, sizeof(*r));
    r->boot_id = id;
    r->uptime_s = 100 * id;
    r->reset_code = 4;
    snprintf(r->reason, sizeof(r->reason), "Crash (panic)");
    r->hashrate_ths = 12.5f;
    r->chip_c = 61.0f;
    r->board_c = 45.0f;
    r->vr_c = 50.0f;
    r->power_w = 120.0f;
    snprintf(r->pool, sizeof(r->pool), "public-pool.io");
    r->panic_pc = 0x42001234;
    r->panic_bt[0] = 0x42001234;
    r->panic_bt_n = 1;
    snprintf(r->logs, sizeof(r->logs), "%s", logs);
    r->log_len = (uint16_t)strlen(r->logs);
    rr_seal(r);
}

static void test_restart(void)
{
    rr_report_t *a = calloc(1, sizeof(*a)), *b = calloc(1, sizeof(*b));
    rr_history_t *h = calloc(1, sizeof(*h)), *h2 = calloc(1, sizeof(*h2));
    uint8_t *buf = malloc(RR_HISTORY_MAX);
    CHECK(a && b && h && h2 && buf);

    make_report(a, 1, "first line\nsecond line\n");
    CHECK(rr_valid(a));
    size_t n = rr_serialize(a, buf, RR_HISTORY_MAX);
    CHECK(n > 0 && n < sizeof(*a));
    CHECK(rr_deserialize(buf, n, b));
    CHECK(memcmp(a, b, sizeof(*a)) == 0);
    CHECK(rr_serialize(a, buf, n - 1) == 0);
    CHECK(!rr_deserialize(buf, n - 1, b));
    buf[n - 5] ^= 1;
    CHECK(!rr_deserialize(buf, n, b));

    make_report(a, 2, "");
    n = rr_serialize(a, buf, RR_HISTORY_MAX);
    CHECK(n && rr_deserialize(buf, n, b) && b->log_len == 0 && b->boot_id == 2);
    make_report(a, 3, "");
    memset(a->logs, 'x', RR_LOG_CAP - 1);
    a->logs[RR_LOG_CAP - 1] = 0;
    a->log_len = RR_LOG_CAP - 1;
    rr_seal(a);
    n = rr_serialize(a, buf, RR_HISTORY_MAX);
    CHECK(n && rr_deserialize(buf, n, b) && b->log_len == RR_LOG_CAP - 1);

    for (uint32_t i = 1; i <= 5; i++) {
        make_report(a, i, "log\n");
        rr_history_push(h, a);
        CHECK(h->count == (i < RR_KEEP ? i : RR_KEEP));
        CHECK(h->r[0].boot_id == i);
    }
    CHECK(RR_KEEP == 3);
    CHECK(h->r[0].boot_id == 5 && h->r[1].boot_id == 4 && h->r[2].boot_id == 3);
    n = rr_history_serialize(h, buf, RR_HISTORY_MAX);
    CHECK(n && rr_history_deserialize(buf, n, h2));
    CHECK(h2->count == 3);
    for (int i = 0; i < 3; i++) CHECK(memcmp(&h->r[i], &h2->r[i], sizeof(rr_report_t)) == 0);
    CHECK(rr_history_serialize(h, buf, n - 1) == 0);
    CHECK(!rr_history_deserialize(buf, n - 1, h2));
    CHECK(h2->count == 0);
    buf[0] = 4;
    CHECK(!rr_history_deserialize(buf, n, h2));

    char text[1024] = "", tail[256];
    for (int i = 1; i <= 30; i++) {
        size_t len = strlen(text);
        snprintf(text + len, sizeof(text) - len, "line %02d\n", i);
    }
    rr_tail_logs(text, strlen(text), tail, sizeof(tail));
    CHECK(strncmp(tail, "line 11\n", 8) == 0);
    CHECK(strstr(tail, "line 30\n") != NULL);
    rr_tail_logs(text, strlen(text), tail, 20);
    CHECK(strcmp(tail, "line 29\nline 30\n") == 0);
    CHECK(rr_tail_logs("", 0, tail, sizeof(tail)) == 0 && tail[0] == 0);

    free(a); free(b); free(h); free(h2); free(buf);
}

int main(void)
{
    test_blocks();
    test_discord();
    test_restart();
    printf("block, Discord and restart report: %d checks passed\n", checks);
    return 0;
}
