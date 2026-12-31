/* Host tests for Costean OS B30 Wi-Fi setup logic and LCD QR rendering. */
#include "setup_core.h"
#include "lcd_setup.h"
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_ssid(void)
{
    char s[SETUP_SSID_MAX];
    uint8_t mac[6] = { 0x02, 0x11, 0x22, 0x33, 0xab, 0x0f };
    setup_format_ssid(mac, s, sizeof(s));
    CHECK(strcmp(s, "Costean_AB0F") == 0, "ssid %s", s);
    uint8_t mac2[6] = { 0, 0, 0, 0, 0x00, 0xff };
    setup_format_ssid(mac2, s, sizeof(s));
    CHECK(strcmp(s, "Costean_00FF") == 0, "ssid %s", s);
    char tiny[8];
    setup_format_ssid(mac, tiny, sizeof(tiny));
    CHECK(strlen(tiny) < sizeof(tiny), "small buffer");
}

static void test_qr_escape(void)
{
    char out[128];
    CHECK(setup_wifi_qr_text("Costean_1A2B", out, sizeof(out)) == strlen(out), "len");
    CHECK(strcmp(out, "WIFI:S:Costean_1A2B;T:nopass;;") == 0, "plain %s", out);
    setup_wifi_qr_text("a\\b;c,d:e\"f", out, sizeof(out));
    CHECK(strcmp(out, "WIFI:S:a\\\\b\\;c\\,d\\:e\\\"f;T:nopass;;") == 0, "escaped %s", out);
    char small[10];
    CHECK(setup_wifi_qr_text("Costean_1A2B", small, sizeof(small)) == 0, "overflow");
}

static void write_pgm(const char *path, const lcd_qr_t *q, int scale)
{
    int quiet = 4, total = (q->size + 2 * quiet) * scale;
    FILE *f = fopen(path, "wb");
    fprintf(f, "P5\n%d %d\n255\n", total, total);
    for (int y = 0; y < total; y++)
        for (int x = 0; x < total; x++) {
            int mx = x / scale - quiet, my = y / scale - quiet;
            int black = mx >= 0 && my >= 0 && mx < q->size && my < q->size && q->mod[my][mx];
            fputc(black ? 0 : 255, f);
        }
    fclose(f);
}

static void test_qr_encode(const char *dir)
{
    lcd_qr_t q;
    char payload[96];
    setup_wifi_qr_text("Costean_1A2B", payload, sizeof(payload));
    CHECK(lcd_qr_encode(payload, &q), "encode join");
    CHECK(q.size == 29, "join size %d (expect 29, ECC M)", q.size);
    /* finder pattern corners are black */
    CHECK(q.mod[0][0] && q.mod[0][6] && q.mod[6][0] && !q.mod[1][1], "finder");
    CHECK(lcd_qr_encode("http://192.168.4.1/setup", &q) && q.size == 25, "page size");
    CHECK(lcd_setup_qr_scale(25) == 6, "single QR uses largest whole-pixel scale");
    if (dir) {
        char path[256], cmd[600], line[256];
        const char *texts[3] = { payload, "http://192.168.4.1/setup", "http://192.168.1.50/" };
        for (int i = 0; i < 3; i++) {
            lcd_qr_encode(texts[i], &q);
            snprintf(path, sizeof(path), "%s/qr%d.pgm", dir, i);
            write_pgm(path, &q, 4);
            snprintf(cmd, sizeof(cmd), "zbarimg -q --raw '%s' 2>/dev/null", path);
            FILE *p = popen(cmd, "r");
            line[0] = 0;
            if (p) { if (!fgets(line, sizeof(line), p)) line[0] = 0; pclose(p); }
            line[strcspn(line, "\r\n")] = 0;
            CHECK(strcmp(line, texts[i]) == 0, "zbar decode %d: got '%s' want '%s'", i, line, texts[i]);
        }
        printf("QR decode with zbarimg checked\n");
    }
}

static setup_inputs_t in_none(void) { setup_inputs_t i; memset(&i, 0, sizeof(i)); return i; }

static void test_sm(void)
{
    setup_sm_t s;
    setup_inputs_t in;
    uint32_t t = 1000;

    /* boot without Wi-Fi or Ethernet: setup starts after the boot wait */
    setup_sm_init(&s); in = in_none();
    CHECK(setup_sm_tick(&s, t, &in) == SETUP_EV_NONE && !s.active, "boot waits");
    CHECK(setup_sm_boot_pending(&s), "pending");
    CHECK(setup_sm_tick(&s, SETUP_BOOT_WAIT_MS + 1, &in) == SETUP_EV_STARTED && s.active, "boot starts setup");
    CHECK(setup_sm_lcd_setup(&s), "lcd setup");
    CHECK(setup_sm_seconds_left(&s, SETUP_BOOT_WAIT_MS + 5000) == -1, "never closes when only access");
    CHECK(setup_sm_tick(&s, SETUP_BOOT_WAIT_MS + 3u * SETUP_TIMEOUT_MS, &in) == SETUP_EV_NONE && s.active, "still on after 45 min");

    /* boot with saved Wi-Fi: no auto setup */
    setup_sm_init(&s); in = in_none(); in.saved_wifi = true;
    setup_sm_tick(&s, t, &in);
    setup_sm_tick(&s, SETUP_BOOT_WAIT_MS + 1, &in);
    CHECK(!s.active, "saved wifi no setup");

    /* boot with Ethernet: no setup AP; Connected screen with Ethernet IP for 2 minutes */
    setup_sm_init(&s); in = in_none(); in.eth_link = true; in.eth_ok = true;
    snprintf(in.eth_ip, sizeof(in.eth_ip), "192.168.1.50");
    setup_sm_tick(&s, 3000, &in);
    CHECK(!s.active && !setup_sm_boot_pending(&s), "boot with ethernet: no setup AP");
    CHECK(setup_sm_lcd_connected(&s, 3000) && s.lcd_eth && strcmp(s.lcd_ip, "192.168.1.50") == 0, "ethernet connected screen");
    CHECK(setup_sm_lcd_connected(&s, 3000 + SETUP_LCD_SUCCESS_MS - 1), "connected still shown");
    setup_sm_tick(&s, 3000 + SETUP_LCD_SUCCESS_MS, &in);
    CHECK(!setup_sm_lcd_connected(&s, 3000 + SETUP_LCD_SUCCESS_MS), "connected ends after 2 min");

    /* Ethernet links late but within 20 s and gets a lease: no setup AP */
    setup_sm_init(&s); in = in_none();
    setup_sm_tick(&s, 1000, &in);
    in.eth_link = true;
    setup_sm_tick(&s, 12000, &in);
    CHECK(setup_sm_boot_pending(&s) && !s.active, "link up, waiting for lease");
    in.eth_ok = true; snprintf(in.eth_ip, sizeof(in.eth_ip), "192.168.1.51");
    setup_sm_tick(&s, 25000, &in);
    CHECK(!s.active && setup_sm_lcd_connected(&s, 25000), "late ethernet lease: no setup");
    setup_sm_tick(&s, 60000, &in);
    CHECK(!s.active, "still no setup");

    /* link up at 20 s but lease never comes: setup starts after the lease grace */
    setup_sm_init(&s); in = in_none(); in.eth_link = true;
    setup_sm_tick(&s, 1000, &in);
    setup_sm_tick(&s, SETUP_BOOT_WAIT_MS + 1, &in);
    CHECK(!s.active && setup_sm_boot_pending(&s), "grace");
    CHECK(setup_sm_tick(&s, SETUP_BOOT_LEASE_MS + 1, &in) == SETUP_EV_STARTED, "no lease -> setup");

    /* click on and off */
    setup_sm_init(&s); in = in_none(); in.saved_wifi = true; in.wifi_ok = true;
    setup_sm_tick(&s, t, &in); setup_sm_tick(&s, 30000, &in);
    CHECK(!s.active, "off");
    CHECK(setup_sm_button(&s, 40000, &in) == SETUP_EV_STARTED && s.active, "click on");
    CHECK(setup_sm_seconds_left(&s, 40000) == 900, "15 min left, got %d", setup_sm_seconds_left(&s, 40000));
    CHECK(setup_sm_button(&s, 41000, &in) == SETUP_EV_STOPPED_USER && !s.active, "click off");
    CHECK(setup_sm_button(&s, 42000, &in) == SETUP_EV_STARTED, "click on again");
    CHECK(setup_sm_tick(&s, 42000 + SETUP_TIMEOUT_MS - 1, &in) == SETUP_EV_NONE && s.active, "before timeout");
    CHECK(setup_sm_tick(&s, 42000 + SETUP_TIMEOUT_MS, &in) == SETUP_EV_CLOSED_TIMEOUT && !s.active, "timeout close");

    /* web start while Ethernet is up: 15 min rule */
    setup_sm_init(&s); in = in_none(); in.eth_link = in.eth_ok = true;
    setup_sm_tick(&s, 2000, &in);
    CHECK(setup_sm_start(&s, 5000, &in, SETUP_SRC_WEB) == SETUP_EV_STARTED, "web start");
    CHECK(setup_sm_tick(&s, 5000 + SETUP_TIMEOUT_MS, &in) == SETUP_EV_CLOSED_TIMEOUT, "web timeout");

    /* setup running, Ethernet gets an IP later: 15 min counted from then */
    setup_sm_init(&s); in = in_none();
    setup_sm_tick(&s, 0, &in);
    setup_sm_tick(&s, SETUP_BOOT_WAIT_MS + 1, &in);
    CHECK(s.active, "boot setup");
    uint32_t t_eth = SETUP_BOOT_WAIT_MS + 600000;
    in.eth_link = in.eth_ok = true;
    setup_sm_tick(&s, t_eth, &in);
    CHECK(setup_sm_tick(&s, t_eth + SETUP_TIMEOUT_MS - 1000, &in) == SETUP_EV_NONE && s.active, "eth later, not yet");
    CHECK(setup_sm_seconds_left(&s, t_eth + 60000) == 840, "left %d", setup_sm_seconds_left(&s, t_eth + 60000));
    /* Ethernet drops: timer cancelled */
    in.eth_link = in.eth_ok = false;
    setup_sm_tick(&s, t_eth + SETUP_TIMEOUT_MS - 500, &in);
    CHECK(setup_sm_tick(&s, t_eth + 2 * SETUP_TIMEOUT_MS, &in) == SETUP_EV_NONE && s.active, "eth lost, stays on");
    in.eth_ok = in.eth_link = true;
    setup_sm_tick(&s, t_eth + 2 * SETUP_TIMEOUT_MS + 1000, &in);
    CHECK(setup_sm_tick(&s, t_eth + 3 * SETUP_TIMEOUT_MS + 1000, &in) == SETUP_EV_CLOSED_TIMEOUT, "closes 15 min after eth returns");

    /* join from setup page: success hold, then close; LCD connected 2 min */
    setup_sm_init(&s); in = in_none();
    setup_sm_tick(&s, 0, &in);
    setup_sm_tick(&s, SETUP_BOOT_WAIT_MS + 1, &in);
    setup_sm_joined(&s, 60000, "192.168.1.51");
    CHECK(!setup_sm_lcd_setup(&s), "setup screen replaced");
    CHECK(setup_sm_lcd_connected(&s, 60000) && !s.lcd_eth, "wifi connected screen");
    CHECK(s.active, "AP stays during hold");
    CHECK(setup_sm_tick(&s, 60000 + SETUP_SUCCESS_HOLD_MS - 1, &in) == SETUP_EV_NONE && s.active, "hold");
    in.wifi_ok = true;
    CHECK(setup_sm_tick(&s, 60000 + SETUP_SUCCESS_HOLD_MS, &in) == SETUP_EV_CLOSED_JOINED && !s.active, "closed after join");
    CHECK(setup_sm_lcd_connected(&s, 60000 + SETUP_LCD_SUCCESS_MS - 1), "lcd connected 2 min");
    setup_sm_tick(&s, 60000 + SETUP_LCD_SUCCESS_MS, &in);
    CHECK(!setup_sm_lcd_connected(&s, 60000 + SETUP_LCD_SUCCESS_MS), "lcd connected done");

    /* manual stop is allowed even when it is the only access */
    setup_sm_init(&s); in = in_none();
    setup_sm_tick(&s, 0, &in); setup_sm_tick(&s, 30000, &in);
    CHECK(s.active && setup_sm_stop(&s) == SETUP_EV_STOPPED_USER && !s.active, "manual stop");
    setup_sm_tick(&s, 90000, &in);
    CHECK(!s.active, "boot decision not repeated");
}

static void test_button(void)
{
    setup_btn_t b;
    setup_btn_init(&b, false, 0);
    int clicks = 0;
    #define FEED(p, t) do { if (setup_btn_feed(&b, p, t)) clicks++; } while (0)
    /* bounce on press */
    FEED(true, 100); FEED(false, 105); FEED(true, 110); FEED(true, 150);
    FEED(false, 400); FEED(true, 405); FEED(false, 410); FEED(false, 450);
    CHECK(clicks == 1, "debounced click %d", clicks);
    /* too short */
    FEED(true, 1000); FEED(true, 1040); FEED(false, 1030 + 0); FEED(false, 1045); FEED(false, 1080);
    CHECK(clicks == 1, "short bounce ignored %d", clicks);
    /* long press ignored */
    FEED(true, 2000); FEED(true, 2040); FEED(false, 5500); FEED(false, 5540);
    CHECK(clicks == 1, "long press ignored %d", clicks);
    /* exactly 2 s ok */
    FEED(true, 7000); FEED(true, 7040); FEED(false, 9000); FEED(false, 9040);
    CHECK(clicks == 2, "2 s click %d", clicks);
    #undef FEED
}

static void test_portal(void)
{
    CHECK(setup_classify_path("/generate_204") == SETUP_PATH_PORTAL, "android");
    CHECK(setup_classify_path("/gen_204") == SETUP_PATH_PORTAL, "android 2");
    CHECK(setup_classify_path("/hotspot-detect.html") == SETUP_PATH_PORTAL, "apple");
    CHECK(setup_classify_path("/connecttest.txt") == SETUP_PATH_PORTAL, "windows");
    CHECK(setup_classify_path("/ncsi.txt") == SETUP_PATH_PORTAL, "ncsi");
    CHECK(setup_classify_path("/hotspot-detect.html?foo=1") == SETUP_PATH_PORTAL, "query");
    CHECK(setup_classify_path("/setup") == SETUP_PATH_SETUP_PAGE, "setup");
    CHECK(setup_classify_path("/setup?x=1") == SETUP_PATH_SETUP_PAGE, "setup query");
    CHECK(setup_classify_path("/") == SETUP_PATH_OTHER, "root");
    CHECK(setup_classify_path("/generate_204x") == SETUP_PATH_OTHER, "prefix");
    CHECK(setup_classify_path("/api/status") == SETUP_PATH_OTHER, "api");
    CHECK(setup_classify_path(NULL) == SETUP_PATH_OTHER, "null");
}

static void test_allowlist(void)
{
    CHECK(setup_ap_path_allowed("GET", "/setup"), "setup page");
    CHECK(setup_ap_path_allowed("GET", "/api/wifi/scan"), "scan");
    CHECK(setup_ap_path_allowed("GET", "/api/setup/status"), "status");
    CHECK(setup_ap_path_allowed("POST", "/api/setup/wifi"), "wifi config");
    const char *denied[] = { "/api/tuning", "/api/ota", "/api/factory-reset", "/api/config", "/api/standby",
                             "/api/resume", "/api/schedule", "/api/reboot", "/", "/api/setup/start",
                             "/api/setup/stop", "/api/discord", "/api/status" };
    for (size_t i = 0; i < sizeof(denied) / sizeof(denied[0]); i++) {
        CHECK(!setup_ap_path_allowed("GET", denied[i]) || strcmp(denied[i], "/api/setup/start") == 0, "GET %s denied", denied[i]);
        CHECK(!setup_ap_path_allowed("POST", denied[i]), "POST %s denied", denied[i]);
    }
    CHECK(!setup_ap_path_allowed("POST", "/api/setup/start"), "start denied on AP");
    CHECK(!setup_ap_path_allowed("GET", "/api/setup/wifi"), "wifi is POST only");
    CHECK(!setup_ap_path_allowed("POST", "/setup"), "setup page GET only");
    CHECK(!setup_ap_path_allowed(NULL, "/setup"), "null");
}

static void test_join_and_save(void)
{
    setup_join_t j;
    setup_join_begin(&j, 1000, "HomeNet", true, true, true);
    CHECK(j.phase == SJ_DISCONNECTING && setup_join_owns_station(&j), "wait for old disconnect");
    setup_join_on_associated(&j, "HomeNet");
    setup_join_on_ip(&j);
    CHECK(j.phase == SJ_DISCONNECTING, "old IP is not success");
    setup_join_tick(&j, 2000);
    CHECK(j.phase == SJ_DISCONNECTING, "still waiting for old disconnect");
    setup_join_on_disconnected(&j, 2100, 8);
    CHECK(j.phase == SJ_READY, "old disconnect allows new connection");
    setup_join_connect_issued(&j, true);
    setup_join_on_ip(&j);
    CHECK(j.phase == SJ_CONNECTING, "IP before association ignored");
    setup_join_on_associated(&j, "OtherNet");
    setup_join_on_ip(&j);
    CHECK(j.phase == SJ_CONNECTING, "different network ignored");
    setup_join_on_associated(&j, "HomeNet");
    setup_join_on_ip(&j);
    CHECK(j.phase == SJ_DONE && !setup_join_owns_station(&j), "new connection done");

    setup_join_begin(&j, 0, "HomeNet", true, false, false);
    CHECK(j.phase == SJ_READY, "idle station connects immediately");
    setup_join_connect_issued(&j, true);
    setup_join_on_disconnected(&j, 1000, 15);
    CHECK(j.phase == SJ_CONNECTING && j.retry, "first handshake failure retries");
    setup_join_on_disconnected(&j, 3000, 15);
    CHECK(j.phase == SJ_FAILED && strstr(j.error, "Wrong Wi-Fi password"), "wrong password shown");
    CHECK(setup_join_owns_station(&j) && !j.retry, "stop retrying wrong password");

    setup_join_begin(&j, 0, "HomeNet", true, false, false);
    setup_join_connect_issued(&j, true);
    setup_join_on_disconnected(&j, 500, 202);
    CHECK(j.phase == SJ_FAILED && strstr(j.error, "Wrong Wi-Fi password"), "auth failure");

    setup_join_begin(&j, 0, "HomeNet", false, false, false);
    setup_join_connect_issued(&j, true);
    setup_join_on_disconnected(&j, 500, 201);
    setup_join_tick(&j, SETUP_JOIN_TIMEOUT_MS);
    CHECK(j.phase == SJ_FAILED && strstr(j.error, "not found"), "timeout network not found");

    setup_join_begin(&j, 0, "HomeNet", false, false, false);
    setup_join_connect_issued(&j, true);
    setup_join_tick(&j, SETUP_JOIN_TIMEOUT_MS - 1);
    CHECK(j.phase == SJ_CONNECTING, "before join timeout");
    setup_join_tick(&j, SETUP_JOIN_TIMEOUT_MS);
    CHECK(j.phase == SJ_FAILED && strstr(j.error, "Timed out"), "general timeout");

    setup_join_begin(&j, 0, "HomeNet", true, true, true);
    setup_join_tick(&j, SETUP_JOIN_DISCONNECT_MS);
    CHECK(j.phase == SJ_FAILED, "old connection did not close");
    setup_join_begin(&j, 0, "HomeNet", true, true, false);
    setup_join_tick(&j, SETUP_JOIN_IDLE_GRACE_MS);
    CHECK(j.phase == SJ_READY, "connecting station without event proceeds");

    b30_config_t *before = malloc(sizeof(*before)), *after = malloc(sizeof(*after));
    CHECK(before && after, "alloc");
    if (before && after) {
        memset(before, 0x5A, sizeof(*before));
        memcpy(after, before, sizeof(*after));
        b30_ip_cfg_t ip;
        memset(&ip, 0, sizeof(ip));
        ip.dhcp = true;
        CHECK(setup_apply_wifi_config(after, "NewNetwork", "newpassword", &ip) == NULL, "save dhcp");
        CHECK(strcmp(after->wifi_ssid, "NewNetwork") == 0 && strcmp(after->wifi_pass, "newpassword") == 0, "saved credentials");
        CHECK(after->wifi_ip.dhcp && !after->wifi_ip.ip[0], "saved dhcp");
#define OFFSET_ALLOWED(i) \
    (((i) >= offsetof(b30_config_t, wifi_ssid) && (i) < offsetof(b30_config_t, wifi_ssid) + sizeof(after->wifi_ssid)) || \
     ((i) >= offsetof(b30_config_t, wifi_pass) && (i) < offsetof(b30_config_t, wifi_pass) + sizeof(after->wifi_pass)) || \
     ((i) >= offsetof(b30_config_t, wifi_ip) && (i) < offsetof(b30_config_t, wifi_ip) + sizeof(after->wifi_ip)))
        bool same = true;
        for (size_t i = 0; i < sizeof(*after); i++)
            if (!OFFSET_ALLOWED(i) && ((unsigned char *)before)[i] != ((unsigned char *)after)[i]) same = false;
        CHECK(same, "all other settings unchanged (DHCP)");

        ip.dhcp = false;
        snprintf(ip.ip, sizeof(ip.ip), "192.168.1.50");
        snprintf(ip.netmask, sizeof(ip.netmask), "255.255.255.0");
        snprintf(ip.gateway, sizeof(ip.gateway), "192.168.1.1");
        CHECK(setup_apply_wifi_config(after, "OpenNet", "", &ip) == NULL, "save static");
        CHECK(!after->wifi_ip.dhcp && strcmp(after->wifi_ip.ip, "192.168.1.50") == 0 && after->wifi_pass[0] == 0, "static and open");
        same = true;
        for (size_t i = 0; i < sizeof(*after); i++)
            if (!OFFSET_ALLOWED(i) && ((unsigned char *)before)[i] != ((unsigned char *)after)[i]) same = false;
        CHECK(same, "all other settings unchanged (static)");
#undef OFFSET_ALLOWED

        memcpy(after, before, sizeof(*after));
        CHECK(setup_apply_wifi_config(after, "", "x", &ip) != NULL, "reject empty ssid");
        CHECK(setup_apply_wifi_config(after, "123456789012345678901234567890123", "x", &ip) != NULL, "reject long ssid");
        CHECK(memcmp(after, before, sizeof(*after)) == 0, "invalid input changes nothing");
    }
    free(before);
    free(after);
}

static void check_screen(const setup_steps_t *steps, const char *dir, const char *expected)
{
    lcd_setup_view_t v;
    memset(&v, 0, sizeof(v));
    snprintf(v.ssid, sizeof(v.ssid), "Costean_1A2B");
    v.step2 = steps->step2;
    snprintf(v.phone_ip, sizeof(v.phone_ip), "%s", setup_steps_phone_ip(steps));

    lcd_qr_t q;
    CHECK(lcd_setup_qr_encode(&v, &q), "encode step");
    int scale = lcd_setup_qr_scale(q.size);
    CHECK(q.size == 25 && scale >= 5, "large QR size %d scale %d", q.size, scale);

    if (dir) {
        char path[256], cmd[600], line[256];
        snprintf(path, sizeof(path), "%s/setup-screen.pgm", dir);
        write_pgm(path, &q, scale);
        snprintf(cmd, sizeof(cmd), "zbarimg -q --raw '%s' 2>/dev/null", path);
        FILE *p = popen(cmd, "r");
        size_t n = 0;
        if (p) { n = fread(line, 1, sizeof(line) - 1, p); pclose(p); }
        line[n] = 0;
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        CHECK(strcmp(line, expected) == 0, "screen decodes only '%s', got '%s'", expected, line);
    }
}

static void test_lcd_steps(const char *dir)
{
    const char *join = "WIFI:S:Costean_1A2B;T:nopass;;";
    const char *page = "http://192.168.4.1";
    const uint8_t a[6] = { 2, 0, 0, 0, 0, 1 }, b[6] = { 2, 0, 0, 0, 0, 2 };
    setup_steps_t s;
    setup_steps_reset(&s);

    CHECK(!s.step2 && !setup_steps_phone_ip(&s)[0], "starts at step 1");
    check_screen(&s, dir, join);

    setup_steps_on_lease(&s, a, "");
    CHECK(!s.step2, "no lease keeps step 1");

    setup_steps_on_lease(&s, a, "192.168.1.50");
    CHECK(s.step2 && strcmp(setup_steps_phone_ip(&s), "192.168.1.50") == 0, "lease moves to step 2");
    check_screen(&s, dir, page);

    setup_steps_on_disconnect(&s, a, 0);
    CHECK(!s.step2 && !setup_steps_phone_ip(&s)[0], "last client leaving returns to step 1");
    check_screen(&s, dir, join);

    setup_steps_on_lease(&s, a, "192.168.1.50");
    setup_steps_on_lease(&s, b, "192.168.1.51");
    setup_steps_on_lease(&s, b, "192.168.1.51");
    CHECK(s.leased == 2, "lease renewal does not duplicate client");
    setup_steps_on_disconnect(&s, b, 1);
    CHECK(s.step2 && strcmp(setup_steps_phone_ip(&s), "192.168.1.50") == 0, "remaining client keeps step 2");
    check_screen(&s, dir, page);
    setup_steps_on_disconnect(&s, a, 0);
    CHECK(!s.step2, "every client left");

    for (int i = 0; i < SETUP_STEP_CLIENTS + 3; i++) {
        uint8_t m[6] = { 2, 0, 0, 0, 1, (uint8_t)i };
        setup_steps_on_lease(&s, m, "192.168.1.1");
    }
    CHECK(s.step2 && s.leased == SETUP_STEP_CLIENTS, "client list stays bounded");
    setup_steps_reset(&s);
    CHECK(!s.step2 && s.leased == 0, "new setup session starts at step 1");
}

int main(int argc, char **argv)
{
    test_ssid();
    test_qr_escape();
    test_qr_encode(argc > 1 ? argv[1] : NULL);
    test_lcd_steps(argc > 1 ? argv[1] : NULL);
    test_sm();
    test_button();
    test_portal();
    test_allowlist();
    test_join_and_save();
    printf("test_setup: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
