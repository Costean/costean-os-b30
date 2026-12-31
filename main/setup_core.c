/* Costean OS B30: Wi-Fi setup mode, pure logic. */
#include "setup_core.h"
#include <stdio.h>
#include <string.h>

void setup_format_ssid(const uint8_t mac[6], char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (!mac) { out[0] = '\0'; return; }
    snprintf(out, cap, "Costean_%02X%02X", mac[4], mac[5]);
}

size_t setup_wifi_qr_text(const char *ssid, char *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!ssid) return 0;
    size_t n = 0;
    const char *pre = "WIFI:S:";
    const char *post = ";T:nopass;;";
    for (const char *p = pre; *p; p++) { if (n + 1 >= cap) goto fail; out[n++] = *p; }
    for (const unsigned char *p = (const unsigned char *)ssid; *p; p++) {
        bool special = (*p == '\\' || *p == ';' || *p == ',' || *p == ':' || *p == '"');
        if (n + (special ? 2u : 1u) + 1 > cap) goto fail;
        if (special) out[n++] = '\\';
        out[n++] = (char)*p;
    }
    for (const char *p = post; *p; p++) { if (n + 1 >= cap) goto fail; out[n++] = *p; }
    out[n] = '\0';
    return n;
fail:
    out[0] = '\0';
    return 0;
}

static bool path_is(const char *uri, const char *path)
{
    if (!uri) return false;
    size_t n = strlen(path);
    if (strncmp(uri, path, n) != 0) return false;
    return uri[n] == '\0' || uri[n] == '?';
}

setup_path_t setup_classify_path(const char *uri)
{
    static const char *const portal[] = {
        "/generate_204", "/gen_204",                 /* Android */
        "/hotspot-detect.html", "/library/test/success.html", /* Apple */
        "/connecttest.txt", "/ncsi.txt", "/redirect", /* Windows */
        "/canonical.html", "/success.txt",
        "/fwlink", "/fwlink/",
    };
    if (path_is(uri, "/setup") || path_is(uri, "/setup/")) return SETUP_PATH_SETUP_PAGE;
    for (size_t i = 0; i < sizeof(portal) / sizeof(portal[0]); i++)
        if (path_is(uri, portal[i])) return SETUP_PATH_PORTAL;
    return SETUP_PATH_OTHER;
}

bool setup_ap_path_allowed(const char *method, const char *uri)
{
    if (!method || !uri) return false;
    if (strcmp(method, "GET") == 0) {
        return path_is(uri, "/setup") || path_is(uri, "/setup/") ||
               path_is(uri, "/api/wifi/scan") || path_is(uri, "/api/setup/status");
    }
    if (strcmp(method, "POST") == 0) return path_is(uri, "/api/setup/wifi");
    return false;
}

static bool other_way_in(const setup_inputs_t *in)
{
    return in && (in->eth_ok || in->wifi_ok);
}

void setup_sm_init(setup_sm_t *s)
{
    memset(s, 0, sizeof(*s));
}

static setup_event_t start_locked(setup_sm_t *s, uint32_t now, const setup_inputs_t *in, setup_source_t src)
{
    if (s->active) return SETUP_EV_NONE;
    s->active = true;
    s->success_pending = false;
    s->started_ms = now;
    s->source = src;
    s->other_access = other_way_in(in);
    s->other_since_ms = now;
    s->lcd_success = false;
    return SETUP_EV_STARTED;
}

setup_event_t setup_sm_tick(setup_sm_t *s, uint32_t now, const setup_inputs_t *in)
{
    if (!s->boot_checked && in) {
        if (in->eth_ok) {
            /* Ethernet link + lease: never auto-start setup; show the Ethernet IP instead. */
            s->boot_checked = true;
            s->eth_seen_ok = true;
            if (!s->active) {
                s->lcd_success = true;
                s->lcd_eth = true;
                s->lcd_success_ms = now;
                snprintf(s->lcd_ip, sizeof(s->lcd_ip), "%s", in->eth_ip);
            }
        } else if (now < SETUP_BOOT_WAIT_MS || (in->eth_link && now < SETUP_BOOT_LEASE_MS)) {
            /* Still waiting: Ethernet may link and get its lease shortly after boot. */
        } else {
            s->boot_checked = true;
            /* No saved Wi-Fi and no Ethernet IP (no link, or link without a lease): setup is needed. */
            if (!in->saved_wifi && !in->eth_ok && !s->active)
                return start_locked(s, now, in, SETUP_SRC_BOOT);
        }
    }
    if (in && in->eth_ok) s->eth_seen_ok = true;
    if (s->lcd_success && (uint32_t)(now - s->lcd_success_ms) >= SETUP_LCD_SUCCESS_MS)
        s->lcd_success = false;
    if (!s->active) return SETUP_EV_NONE;

    if (s->success_pending) {
        if ((uint32_t)(now - s->success_ms) >= SETUP_SUCCESS_HOLD_MS) {
            s->active = false;
            s->success_pending = false;
            return SETUP_EV_CLOSED_JOINED;
        }
        return SETUP_EV_NONE;
    }

    bool other = other_way_in(in);
    if (other != s->other_access) {
        s->other_access = other;
        s->other_since_ms = now;
    }
    if (other && (uint32_t)(now - s->other_since_ms) >= SETUP_TIMEOUT_MS) {
        s->active = false;
        return SETUP_EV_CLOSED_TIMEOUT;
    }
    return SETUP_EV_NONE;
}

setup_event_t setup_sm_start(setup_sm_t *s, uint32_t now, const setup_inputs_t *in, setup_source_t src)
{
    s->boot_checked = true;
    return start_locked(s, now, in, src);
}

setup_event_t setup_sm_stop(setup_sm_t *s)
{
    s->boot_checked = true;
    if (!s->active) return SETUP_EV_NONE;
    s->active = false;
    s->success_pending = false;
    return SETUP_EV_STOPPED_USER;
}

setup_event_t setup_sm_button(setup_sm_t *s, uint32_t now, const setup_inputs_t *in)
{
    if (s->active) return setup_sm_stop(s);
    return setup_sm_start(s, now, in, SETUP_SRC_BUTTON);
}

void setup_sm_joined(setup_sm_t *s, uint32_t now, const char *ip)
{
    s->lcd_success = true;
    s->lcd_eth = false;
    s->lcd_success_ms = now;
    snprintf(s->lcd_ip, sizeof(s->lcd_ip), "%s", ip ? ip : "");
    if (s->active) {
        s->success_pending = true;
        s->success_ms = now;
    }
}

int setup_sm_seconds_left(const setup_sm_t *s, uint32_t now)
{
    if (!s->active) return 0;
    if (s->success_pending) {
        uint32_t el = (uint32_t)(now - s->success_ms);
        return el >= SETUP_SUCCESS_HOLD_MS ? 0 : (int)((SETUP_SUCCESS_HOLD_MS - el + 999) / 1000);
    }
    if (!s->other_access) return -1;
    uint32_t el = (uint32_t)(now - s->other_since_ms);
    return el >= SETUP_TIMEOUT_MS ? 0 : (int)((SETUP_TIMEOUT_MS - el + 999) / 1000);
}

bool setup_sm_boot_pending(const setup_sm_t *s) { return !s->boot_checked; }

bool setup_sm_lcd_setup(const setup_sm_t *s) { return s->active && !s->success_pending; }

bool setup_sm_lcd_connected(const setup_sm_t *s, uint32_t now)
{
    return s->lcd_success && (uint32_t)(now - s->lcd_success_ms) < SETUP_LCD_SUCCESS_MS;
}

void setup_btn_init(setup_btn_t *b, bool raw_pressed, uint32_t now)
{
    memset(b, 0, sizeof(*b));
    b->stable_pressed = raw_pressed;
    b->last_raw = raw_pressed;
    b->last_change_ms = now;
    b->pressed_at_ms = now;
}

bool setup_btn_feed(setup_btn_t *b, bool raw, uint32_t now)
{
    if (raw != b->last_raw) {
        b->last_raw = raw;
        b->last_change_ms = now;
        return false;
    }
    if (raw == b->stable_pressed) return false;
    if ((uint32_t)(now - b->last_change_ms) < SETUP_BTN_DEBOUNCE_MS) return false;
    b->stable_pressed = raw;
    if (raw) {
        b->pressed_at_ms = b->last_change_ms;
        return false;
    }
    uint32_t held = (uint32_t)(b->last_change_ms - b->pressed_at_ms);
    return held >= SETUP_BTN_MIN_MS && held <= SETUP_BTN_MAX_MS;
}

/* ---------------- setup join sequence ---------------- */

void setup_join_begin(setup_join_t *j, uint32_t now, const char *ssid, bool secured, bool old_active, bool old_associated)
{
    memset(j, 0, sizeof(*j));
    j->started_ms = now;
    j->secured = secured;
    j->was_associated = old_associated;
    j->error = "";
    snprintf(j->ssid, sizeof(j->ssid), "%s", ssid ? ssid : "");
    j->phase = old_active || old_associated ? SJ_DISCONNECTING : SJ_READY;
}

void setup_join_connect_issued(setup_join_t *j, bool ok)
{
    if (!ok) {
        j->phase = SJ_FAILED;
        j->error = "Could not start the Wi-Fi connection. Try again.";
        return;
    }
    j->phase = SJ_CONNECTING;
    j->associated = false;
    j->retry = false;
}

void setup_join_on_associated(setup_join_t *j, const char *ssid)
{
    if (j->phase == SJ_CONNECTING)
        j->associated = ssid && strcmp(ssid, j->ssid) == 0;
}

void setup_join_on_disconnected(setup_join_t *j, uint32_t now, uint8_t reason)
{
    if (j->phase == SJ_DISCONNECTING) {
        j->phase = SJ_READY;
        return;
    }
    if (j->phase != SJ_CONNECTING) return;
    j->associated = false;
    j->last_reason = reason;
    /* ESP-IDF: 14 MIC failure, 15 four-way handshake timeout, 23 802.1X failure,
     * 202 authentication failed, 204 handshake timeout. */
    bool auth = reason == 14 || reason == 15 || reason == 23 || reason == 202 || reason == 204;
    if (auth && j->secured) {
        j->auth_failures++;
        if (j->auth_failures >= 2 || reason == 202) {
            j->phase = SJ_FAILED;
            j->retry = false;
            j->error = "Wrong Wi-Fi password. Check the password and try again.";
            return;
        }
    }
    j->retry = true;
    j->last_fail_ms = now;
}

void setup_join_on_ip(setup_join_t *j)
{
    if (j->phase == SJ_CONNECTING && j->associated) {
        j->phase = SJ_DONE;
        j->retry = false;
    }
}

void setup_join_tick(setup_join_t *j, uint32_t now)
{
    if (j->phase != SJ_DISCONNECTING && j->phase != SJ_READY && j->phase != SJ_CONNECTING) return;
    uint32_t el = (uint32_t)(now - j->started_ms);
    if (j->phase == SJ_DISCONNECTING) {
        if (!j->was_associated && el >= SETUP_JOIN_IDLE_GRACE_MS) {
            /* An attempt that never associated may end without a disconnect event. */
            j->phase = SJ_READY;
        } else if (j->was_associated && el >= SETUP_JOIN_DISCONNECT_MS) {
            j->phase = SJ_FAILED;
            j->error = "Could not close the previous Wi-Fi connection. Try again.";
            return;
        }
    }
    if (el >= SETUP_JOIN_TIMEOUT_MS) {
        bool had_auth = j->auth_failures > 0;
        bool no_ap = j->last_reason == 201;
        bool associated = j->associated;
        j->phase = SJ_FAILED;
        j->retry = false;
        if (had_auth) j->error = "Wrong Wi-Fi password. Check the password and try again.";
        else if (associated) j->error = "Joined the Wi-Fi network but did not get an IP address. Check the router or IP settings.";
        else if (no_ap) j->error = "Wi-Fi network not found. Check the name, or tick Hidden network, and try again.";
        else j->error = "Timed out connecting to Wi-Fi. Check the network name and password and try again.";
    }
}

bool setup_join_owns_station(const setup_join_t *j)
{
    return j->phase == SJ_DISCONNECTING || j->phase == SJ_READY || j->phase == SJ_CONNECTING || j->phase == SJ_FAILED;
}

const char *setup_apply_wifi_config(b30_config_t *cfg, const char *ssid, const char *pass, const b30_ip_cfg_t *ip)
{
    if (!cfg || !ssid || !ssid[0] || strlen(ssid) > 32) return "Enter a network name (1-32 characters)";
    if (!pass) pass = "";
    if (strlen(pass) > 63) return "Password must be at most 63 characters";
    b30_ip_cfg_t next_ip;
    memset(&next_ip, 0, sizeof(next_ip));
    if (!ip || ip->dhcp) {
        next_ip.dhcp = true;
    } else {
        if (!memchr(ip->ip, 0, sizeof(ip->ip)) || !memchr(ip->netmask, 0, sizeof(ip->netmask)) ||
            !memchr(ip->gateway, 0, sizeof(ip->gateway)) || !memchr(ip->dns, 0, sizeof(ip->dns)))
            return "Static IP settings are too long";
        next_ip = *ip;
        next_ip.dhcp = false;
    }
    memset(cfg->wifi_ssid, 0, sizeof(cfg->wifi_ssid));
    memset(cfg->wifi_pass, 0, sizeof(cfg->wifi_pass));
    memcpy(cfg->wifi_ssid, ssid, strlen(ssid));
    memcpy(cfg->wifi_pass, pass, strlen(pass));
    cfg->wifi_ip = next_ip;
    return NULL;
}

/* ---------------- single-QR setup screen steps ---------------- */
void setup_steps_reset(setup_steps_t *s) { memset(s, 0, sizeof(*s)); }

void setup_steps_on_lease(setup_steps_t *s, const uint8_t mac[6], const char *ip)
{
    if (!mac || !ip || !ip[0]) return;
    for (int i = 0; i < s->leased; i++) {
        if (memcmp(s->clients[i].mac, mac, 6) == 0) {
            memmove(&s->clients[i], &s->clients[i + 1], (size_t)(s->leased - i - 1) * sizeof(s->clients[0]));
            s->leased--;
            break;
        }
    }
    if (s->leased == SETUP_STEP_CLIENTS) {
        memmove(&s->clients[0], &s->clients[1], (SETUP_STEP_CLIENTS - 1) * sizeof(s->clients[0]));
        s->leased--;
    }
    memcpy(s->clients[s->leased].mac, mac, 6);
    snprintf(s->clients[s->leased].ip, sizeof(s->clients[s->leased].ip), "%s", ip);
    s->leased++;
    s->step2 = true;
}

void setup_steps_on_disconnect(setup_steps_t *s, const uint8_t mac[6], int remaining)
{
    if (remaining <= 0) {
        setup_steps_reset(s);
        return;
    }
    if (!mac) return;
    for (int i = 0; i < s->leased; i++) {
        if (memcmp(s->clients[i].mac, mac, 6) == 0) {
            memmove(&s->clients[i], &s->clients[i + 1], (size_t)(s->leased - i - 1) * sizeof(s->clients[0]));
            s->leased--;
            break;
        }
    }
}

const char *setup_steps_phone_ip(const setup_steps_t *s)
{
    return s->leased > 0 ? s->clients[s->leased - 1].ip : "";
}
