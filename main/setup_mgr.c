/* Costean OS B30: Wi-Fi setup network, captive-portal DNS, board button, setup join.
 * The button task only reads GPIO0 and toggles the setup network. It never touches ASIC power,
 * fans or tuning. */
#include "setup_mgr.h"
#include "setup_core.h"
#include "net_diag.h"
#include "network_mgr.h"
#include "board_b30.h"
#include "event_log.h"
#include "tune_mgr.h"
#include "driver/gpio.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static const char *TAG = "setup";

static b30_config_t *s_cfg;
static setup_sm_t s_sm;
static setup_btn_t s_btn;
static SemaphoreHandle_t s_lock;
static char s_ssid[20];
static bool s_ap_on = false;
static TaskHandle_t s_dns_task = NULL;
static volatile bool s_dns_run = false;
static int s_dns_sock = -1;

static setup_join_state_t s_join = SETUP_JOIN_IDLE;
static char s_join_ssid[33];
static char s_join_err[96];
static wifi_config_t s_pending_sta;
static b30_ip_cfg_t s_pending_ip;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void lock(void) { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

static void read_inputs(setup_inputs_t *in)
{
    b30_net_status_t n;
    network_mgr_get_status(&n);
    memset(in, 0, sizeof(*in));
    in->saved_wifi = s_cfg && s_cfg->wifi_ssid[0] != '\0';
    in->eth_link = n.eth_link_up;
    in->eth_ok = n.eth_has_ip && n.eth_ip[0];
    in->wifi_ok = n.wifi_connected && n.wifi_ip[0];
    snprintf(in->eth_ip, sizeof(in->eth_ip), "%s", in->eth_ok ? n.eth_ip : "");
}

/* ---------------- captive portal DNS ---------------- */

static void dns_task(void *arg)
{
    (void)arg;
    uint8_t buf[512];
    while (s_dns_run) {
        int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (fd < 0) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        struct sockaddr_in a = { 0 };
        a.sin_family = AF_INET;
        a.sin_port = htons(53);
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
            close(fd);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        s_dns_sock = fd;
        while (s_dns_run) {
            struct sockaddr_in src;
            socklen_t sl = sizeof(src);
            int n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&src, &sl);
            if (n < 12) continue;
            if (buf[2] & 0x80) continue;            /* not a query */
            if (((buf[2] >> 3) & 0x0F) != 0) continue; /* standard query only */
            /* Find end of QNAME */
            int p = 12;
            while (p < n && buf[p] != 0) {
                if (buf[p] & 0xC0) { p = n; break; }
                p += buf[p] + 1;
            }
            if (p >= n || p + 5 > n) continue;
            int qend = p + 5;
            uint16_t qtype = (uint16_t)((buf[p + 1] << 8) | buf[p + 2]);
            uint16_t qclass = (uint16_t)((buf[p + 3] << 8) | buf[p + 4]);
            /* Only answer clients on the setup network. */
            uint32_t sip = ntohl(src.sin_addr.s_addr);
            if ((sip & 0xFFFFFF00u) != 0xC0A80400u) continue;
            buf[2] = (uint8_t)(0x80 | (buf[2] & 0x79) | 0x04); /* QR=1, AA=1, keep opcode/RD */
            buf[3] = 0x00;
            buf[6] = 0; buf[7] = 0;  /* ANCOUNT */
            buf[8] = 0; buf[9] = 0;  /* NSCOUNT */
            buf[10] = 0; buf[11] = 0;
            int len = qend;
            if (qtype == 1 && qclass == 1) { /* A: answer 192.168.4.1 */
                static const uint8_t ans[] = { 0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1E,
                                               0x00, 0x04, 192, 168, 4, 1 };
                if (len + (int)sizeof(ans) <= (int)sizeof(buf)) {
                    memcpy(buf + len, ans, sizeof(ans));
                    len += (int)sizeof(ans);
                    buf[7] = 1;
                }
            }
            sendto(fd, buf, len, 0, (struct sockaddr *)&src, sl);
        }
        s_dns_sock = -1;
        close(fd);
    }
    s_dns_task = NULL;
    vTaskDelete(NULL);
}

static void dns_start(void)
{
    if (s_dns_task) return;
    s_dns_run = true;
    if (xTaskCreate(dns_task, "setup_dns", 4096, NULL, 3, &s_dns_task) != pdPASS) {
        s_dns_task = NULL;
        s_dns_run = false;
        ESP_LOGW(TAG, "Could not start captive DNS");
    }
}

static void dns_stop(void) { s_dns_run = false; }

/* ---------------- AP start / stop ---------------- */

static void offer_own_dns(void)
{
    esp_netif_t *ap = network_mgr_ap_netif();
    if (!ap) return;
    esp_netif_dns_info_t dns = { 0 };
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    uint8_t offer_dns = 1;

    esp_err_t stop = esp_netif_dhcps_stop(ap);
    if (stop != ESP_OK && stop != (ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED))
        ESP_LOGW(TAG, "Could not stop setup DHCP: %s", esp_err_to_name(stop));
    esp_err_t e1 = esp_netif_str_to_ip4(SETUP_AP_IP, &dns.ip.u_addr.ip4);
    if (e1 == ESP_OK) e1 = esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &dns);
    esp_err_t e2 = esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                                         &offer_dns, sizeof(offer_dns));
    esp_err_t e3 = esp_netif_dhcps_start(ap);
    if (e1 != ESP_OK || e2 != ESP_OK || (e3 != ESP_OK && e3 != (ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED)))
        ESP_LOGW(TAG, "Setup network DHCP DNS not set (%d/%d/%d)", e1, e2, e3);
    else
        ESP_LOGI(TAG, "Setup DHCP gives DNS %s", SETUP_AP_IP);
}

/* LCD setup steps. Separate lock: these events run on the default event loop. */
static portMUX_TYPE s_steps_mux = portMUX_INITIALIZER_UNLOCKED;
static setup_steps_t s_steps;

static void steps_reset(void)
{
    portENTER_CRITICAL(&s_steps_mux);
    setup_steps_reset(&s_steps);
    portEXIT_CRITICAL(&s_steps_mux);
}

static void on_steps_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_AP_STAIPASSIGNED) {
        const ip_event_ap_staipassigned_t *e = (const ip_event_ap_staipassigned_t *)data;
        if (!e || e->esp_netif != network_mgr_ap_netif()) return;
        char ip[20];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&e->ip));
        portENTER_CRITICAL(&s_steps_mux);
        setup_steps_on_lease(&s_steps, e->mac, ip);
        portEXIT_CRITICAL(&s_steps_mux);
        ESP_LOGI(TAG, "Setup client got lease %s: showing step 2", ip);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STADISCONNECTED) {
        const wifi_event_ap_stadisconnected_t *e = (const wifi_event_ap_stadisconnected_t *)data;
        wifi_sta_list_t list;
        int remaining = -1;
        if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) {
            remaining = 0;
            for (int i = 0; i < list.num; i++)
                if (!e || memcmp(list.sta[i].mac, e->mac, 6) != 0) remaining++;
        }
        portENTER_CRITICAL(&s_steps_mux);
        if (remaining < 0) {
            /* Driver list unavailable: count the other leased clients. */
            remaining = s_steps.leased;
            if (e) for (int i = 0; i < s_steps.leased; i++)
                if (memcmp(s_steps.clients[i].mac, e->mac, 6) == 0) { remaining--; break; }
        }
        setup_steps_on_disconnect(&s_steps, e ? e->mac : NULL, remaining);
        portEXIT_CRITICAL(&s_steps_mux);
    }
}

static void ap_start(void)
{
    if (s_ap_on) return;
    wifi_config_t ap = { 0 };
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "%s", s_ssid);
    ap.ap.ssid_len = strlen(s_ssid);
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN; /* open so it can be joined by hand from the Wi-Fi list */
    ap.ap.channel = 1;
    steps_reset();
    esp_err_t e = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (e == ESP_OK) e = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "Could not start setup network: %s", esp_err_to_name(e));
        return;
    }
    offer_own_dns();
    s_ap_on = true;
    network_mgr_note_ap(true, s_ssid);
    dns_start();
    ESP_LOGI(TAG, "Setup network %s open at %s", s_ssid, SETUP_AP_IP);
}

static void ap_stop(void)
{
    if (!s_ap_on) return;
    dns_stop();
    esp_err_t e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e != ESP_OK) ESP_LOGW(TAG, "Could not close setup network: %s", esp_err_to_name(e));
    s_ap_on = false;
    steps_reset();
    network_mgr_note_ap(false, NULL);
    network_mgr_join_release();
    ESP_LOGI(TAG, "Setup network closed");
}

static void apply_events(setup_event_t ev)
{
    switch (ev) {
    case SETUP_EV_STARTED:
        ap_start();
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Setup network %s started (%s)", s_ssid,
                         s_sm.source == SETUP_SRC_BOOT ? "boot" : s_sm.source == SETUP_SRC_BUTTON ? "button" : "web");
        break;
    case SETUP_EV_STOPPED_USER:
        ap_stop();
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Setup network stopped by user");
        break;
    case SETUP_EV_CLOSED_JOINED:
        ap_stop();
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Setup network closed: joined Wi-Fi");
        break;
    case SETUP_EV_CLOSED_TIMEOUT:
        ap_stop();
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Setup network closed after 15 minutes");
        break;
    default:
        break;
    }
    /* Keep the radio in step if the AP failed to start earlier. */
    if (s_sm.active && !s_ap_on) ap_start();
    if (!s_sm.active && s_ap_on) ap_stop();
}

/* ---------------- join ---------------- */

static void join_poll(uint32_t now)
{
    if (network_mgr_take_ap_started() && s_ap_on) {
        /* The AP interface starts asynchronously; configure DHCP again once it is up. */
        offer_own_dns();
    }
    if (s_join != SETUP_JOIN_CONNECTING) return;
    setup_join_t j;
    network_mgr_join_get(&j);
    if (j.phase == SJ_READY) {
        network_mgr_join_start_new(&s_pending_sta, &s_pending_ip);
        memset(&s_pending_sta, 0, sizeof(s_pending_sta));
        network_mgr_join_get(&j);
    } else if (j.phase == SJ_CONNECTING) {
        network_mgr_join_retry();
    }
    if (j.phase == SJ_DONE) {
        b30_net_status_t n;
        network_mgr_get_status(&n);
        s_join = SETUP_JOIN_CONNECTED;
        setup_sm_joined(&s_sm, now, n.wifi_ip);
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Wi-Fi setup: joined '%s', IP %s", s_join_ssid, n.wifi_ip);
    } else if (j.phase == SJ_FAILED) {
        s_join = SETUP_JOIN_FAILED;
        memset(&s_pending_sta, 0, sizeof(s_pending_sta));
        snprintf(s_join_err, sizeof(s_join_err), "%s", j.error ? j.error : "Could not connect to Wi-Fi");
        network_mgr_join_failed();
        event_log_record(EV_WARN, EV_CAT_NETWORK, "Wi-Fi setup: could not join '%s'", s_join_ssid);
    }
}

esp_err_t setup_mgr_join(const char *ssid, const char *pass, bool hidden, const b30_ip_cfg_t *ip)
{
    if (!s_cfg) return ESP_ERR_INVALID_STATE;
    b30_config_t *next = malloc(sizeof(*next));
    if (!next) return ESP_ERR_NO_MEM;

    lock();
    if (s_join == SETUP_JOIN_CONNECTING) {
        unlock();
        free(next);
        return ESP_ERR_INVALID_STATE;
    }
    /* Start from the current settings; only Wi-Fi SSID, password and IP mode change. */
    memcpy(next, s_cfg, sizeof(*next));
    const char *err = setup_apply_wifi_config(next, ssid, pass, ip);
    if (err) {
        memset(next, 0, sizeof(*next));
        free(next);
        unlock();
        return ESP_ERR_INVALID_ARG;
    }
    if (tune_mgr_save_config(next) != ESP_OK) {
        memset(next, 0, sizeof(*next));
        free(next);
        unlock();
        return ESP_FAIL;
    }
    memcpy(s_cfg->wifi_ssid, next->wifi_ssid, sizeof(s_cfg->wifi_ssid));
    memcpy(s_cfg->wifi_pass, next->wifi_pass, sizeof(s_cfg->wifi_pass));
    s_cfg->wifi_ip = next->wifi_ip;

    memset(&s_pending_sta, 0, sizeof(s_pending_sta));
    memcpy(s_pending_sta.sta.ssid, next->wifi_ssid, strlen(next->wifi_ssid));
    memcpy(s_pending_sta.sta.password, next->wifi_pass, strlen(next->wifi_pass));
    if (hidden) s_pending_sta.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    s_pending_ip = next->wifi_ip;

    snprintf(s_join_ssid, sizeof(s_join_ssid), "%s", next->wifi_ssid);
    s_join_err[0] = 0;
    s_join = SETUP_JOIN_CONNECTING;
    network_mgr_join_begin(next->wifi_ssid, next->wifi_pass[0] != 0);
    unlock();

    ESP_LOGI(TAG, "Wi-Fi setup: connecting to '%s'", ssid); /* never the password */
    memset(next, 0, sizeof(*next));
    free(next);
    net_diag_set_wifi(network_mgr_sta_netif(), network_mgr_ap_netif(), true);
    return ESP_OK;
}

/* ---------------- task ---------------- */

static void setup_task(void *arg)
{
    (void)arg;
    /* GPIO0 is a strapping pin: configure it only now, after boot. Active low, internal pull-up. */
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << B30_BTN_RST_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    bool btn_ok = gpio_config(&io) == ESP_OK;
    if (!btn_ok) ESP_LOGW(TAG, "Button GPIO%d init failed", B30_BTN_RST_GPIO);
    setup_btn_init(&s_btn, btn_ok && gpio_get_level(B30_BTN_RST_GPIO) == 0, now_ms());
    ESP_LOGI(TAG, "Setup button on GPIO%d (short click toggles setup network)", B30_BTN_RST_GPIO);

    for (;;) {
        uint32_t now = now_ms();
        bool click = false;
        if (btn_ok) {
            /* poll faster than the state machine for debounce */
            for (int i = 0; i < 10; i++) {
                if (setup_btn_feed(&s_btn, gpio_get_level(B30_BTN_RST_GPIO) == 0, now_ms())) click = true;
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        now = now_ms();
        lock();
        setup_inputs_t in;
        read_inputs(&in);
        if (click) {
            setup_event_t ev = setup_sm_button(&s_sm, now, &in);
            ESP_LOGI(TAG, "Button short click: setup network %s", s_sm.active ? "on" : "off");
            apply_events(ev);
        }
        join_poll(now);
        apply_events(setup_sm_tick(&s_sm, now, &in));
        unlock();
    }
}

esp_err_t setup_mgr_start(b30_config_t *cfg)
{
    s_cfg = cfg;
    s_lock = xSemaphoreCreateMutex();
    setup_sm_init(&s_sm);
    uint8_t mac[6] = { 0 };
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) ESP_LOGW(TAG, "Could not read Wi-Fi MAC");
    setup_format_ssid(mac, s_ssid, sizeof(s_ssid));
    steps_reset();
    esp_err_t e1 = esp_event_handler_register(IP_EVENT, IP_EVENT_AP_STAIPASSIGNED, on_steps_event, NULL);
    esp_err_t e2 = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, on_steps_event, NULL);
    if (e1 != ESP_OK || e2 != ESP_OK) ESP_LOGW(TAG, "Could not register setup client events (%d/%d)", e1, e2);
    if (xTaskCreate(setup_task, "setup_mgr", 6144, NULL, 3, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

esp_err_t setup_mgr_request_start(void)
{
    lock();
    setup_inputs_t in;
    read_inputs(&in);
    apply_events(setup_sm_start(&s_sm, now_ms(), &in, SETUP_SRC_WEB));
    bool ok = s_sm.active && s_ap_on;
    unlock();
    return ok ? ESP_OK : ESP_FAIL;
}

esp_err_t setup_mgr_request_stop(void)
{
    lock();
    apply_events(setup_sm_stop(&s_sm));
    unlock();
    return ESP_OK;
}

void setup_mgr_get_status(setup_status_t *out)
{
    if (!out) return;
    lock();
    b30_net_status_t n;
    network_mgr_get_status(&n);
    memset(out, 0, sizeof(*out));
    out->active = s_sm.active && s_ap_on;
    snprintf(out->ssid, sizeof(out->ssid), "%s", s_ssid);
    if (out->active) {
        wifi_sta_list_t list;
        if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) out->clients = list.num;
    }
    out->seconds_left = setup_sm_seconds_left(&s_sm, now_ms());
    out->source = s_sm.source == SETUP_SRC_BOOT ? "boot" : s_sm.source == SETUP_SRC_BUTTON ? "button" : "web";
    out->eth_ok = n.eth_has_ip;
    snprintf(out->eth_ip, sizeof(out->eth_ip), "%s", n.eth_has_ip ? n.eth_ip : "");
    out->wifi_ok = n.wifi_connected;
    snprintf(out->wifi_ip, sizeof(out->wifi_ip), "%s", n.wifi_connected ? n.wifi_ip : "");
    if (s_cfg) {
        snprintf(out->saved_ssid, sizeof(out->saved_ssid), "%s", s_cfg->wifi_ssid);
        out->saved_pass_set = s_cfg->wifi_pass[0] != '\0';
    }
    out->join = s_join;
    snprintf(out->join_ssid, sizeof(out->join_ssid), "%s", s_join_ssid);
    snprintf(out->join_ip, sizeof(out->join_ip), "%s", n.wifi_connected ? n.wifi_ip : "");
    out->join_error = s_join == SETUP_JOIN_FAILED ? s_join_err : "";
    unlock();
}

setup_lcd_t setup_mgr_lcd(char *ssid, size_t ssid_cap, uint32_t *elapsed_ms, char *eth_ip, size_t eth_cap,
                         char *ip, size_t ip_cap, bool *ethernet)
{
    setup_lcd_t r = SETUP_LCD_NONE;
    lock();
    uint32_t now = now_ms();
    b30_net_status_t n;
    network_mgr_get_status(&n);
    if (setup_sm_lcd_setup(&s_sm)) {
        r = SETUP_LCD_SETUP;
        if (ssid) snprintf(ssid, ssid_cap, "%s", s_ssid);
        if (elapsed_ms) *elapsed_ms = now - s_sm.started_ms;
        if (eth_ip) snprintf(eth_ip, eth_cap, "%s", n.eth_has_ip ? n.eth_ip : "");
    } else if (setup_sm_lcd_connected(&s_sm, now)) {
        r = SETUP_LCD_CONNECTED;
        if (ip) snprintf(ip, ip_cap, "%s", s_sm.lcd_eth && n.eth_has_ip ? n.eth_ip : s_sm.lcd_ip);
        if (ethernet) *ethernet = s_sm.lcd_eth;
    }
    unlock();
    return r;
}

bool setup_mgr_lcd_step2(char *phone_ip, size_t cap)
{
    portENTER_CRITICAL(&s_steps_mux);
    bool step2 = s_steps.step2;
    if (phone_ip && cap) snprintf(phone_ip, cap, "%s", setup_steps_phone_ip(&s_steps));
    portEXIT_CRITICAL(&s_steps_mux);
    return step2;
}
