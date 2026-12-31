/* Costean OS B30: Network tab diagnostics (see net_diag.h). */
#include "net_diag.h"
#include "network_mgr.h"
#include "stratum_v1.h"
#include "config_store.h"
#include "event_log.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_netif_net_stack.h"
#include "esp_event.h"
#include "esp_attr.h"
#include "esp_sntp.h"
#include "nvs.h"
#include "lwip/netif.h"
#include "lwip/dhcp.h"
#include "lwip/stats.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <netdb.h>
#include <sys/socket.h>

static const char *TAG = "net_diag";

static esp_eth_handle_t s_eth = NULL;
static esp_netif_t *s_eth_netif = NULL;
static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif = NULL;
static bool s_sta_configured = false;

static SemaphoreHandle_t s_lock = NULL;
#define LOCK()   do { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); } while (0)
#define UNLOCK() do { if (s_lock) xSemaphoreGive(s_lock); } while (0)

static int64_t s_eth_up_us = 0;
static uint32_t s_eth_drops = 0, s_eth_ip_changes = 0;
static bool s_eth_had_ip = false;
static int64_t s_wifi_up_us = 0;
static uint32_t s_wifi_disconnects = 0;
static uint8_t s_wifi_last_reason = 0;
static bool s_wifi_had_ip = false;

typedef struct {
    nc_latency_t lat;
    nc_pending_t pend;
    bool last_is_probe;
    int64_t last_sample_us;
    uint32_t probes;
    uint32_t msgs_tx, msgs_rx;
    uint64_t bytes_tx, bytes_rx;
} leg_lat_t;
static leg_lat_t s_legs[ND_LEGS];

static nc_history_t *s_hist = NULL;
static bool s_dns_ok = false;
static int64_t s_dns_check_us = 0;
static uint32_t s_dns_failures = 0;

static nc_time_cfg_t s_time;
static nc_tz_t s_tz;
static volatile int64_t s_last_sync = 0;
static volatile bool s_synced = false;

static int64_t now_us(void) { return esp_timer_get_time(); }
static int64_t wall_now(void) { time_t t = time(NULL); return t > 1700000000 ? (int64_t)t : 0; }

void net_diag_set_eth(esp_eth_handle_t eth, esp_netif_t *netif) { s_eth = eth; s_eth_netif = netif; }
void net_diag_set_wifi(esp_netif_t *sta, esp_netif_t *ap, bool sta_configured)
{
    s_sta_netif = sta; s_ap_netif = ap; s_sta_configured = sta_configured;
}

void net_diag_note_eth_link(bool up)
{
    if (up) {
        if (!s_eth_up_us) s_eth_up_us = now_us();
    } else {
        if (s_eth_up_us) s_eth_drops++;
        s_eth_up_us = 0;
        s_eth_had_ip = false;
    }
}

void net_diag_note_eth_ip(void)
{
    if (s_eth_had_ip) s_eth_ip_changes++;
    s_eth_had_ip = true;
    if (!s_eth_up_us) s_eth_up_us = now_us();
}

void net_diag_note_wifi_ip(void)
{
    if (!s_wifi_up_us) s_wifi_up_us = now_us();
    s_wifi_had_ip = true;
}

void net_diag_note_wifi_disconnect(uint8_t reason, bool was_connected)
{
    s_wifi_last_reason = reason;
    if (was_connected || s_wifi_had_ip) s_wifi_disconnects++;
    s_wifi_up_us = 0;
    s_wifi_had_ip = false;
}

static const char *wifi_reason_text(uint8_t r)
{
    switch (r) {
        case 0: return "none";
        case WIFI_REASON_UNSPECIFIED: return "unspecified";
        case WIFI_REASON_AUTH_EXPIRE: return "authentication expired";
        case WIFI_REASON_AUTH_LEAVE: return "left the network";
        case WIFI_REASON_ASSOC_EXPIRE: return "association expired";
        case WIFI_REASON_ASSOC_TOOMANY: return "access point full";
        case WIFI_REASON_NOT_AUTHED: return "not authenticated";
        case WIFI_REASON_NOT_ASSOCED: return "not associated";
        case WIFI_REASON_ASSOC_LEAVE: return "station left";
        case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "wrong password (4-way handshake timeout)";
        case WIFI_REASON_BEACON_TIMEOUT: return "beacon timeout (out of range)";
        case WIFI_REASON_NO_AP_FOUND: return "network not found";
        case WIFI_REASON_AUTH_FAIL: return "authentication failed";
        case WIFI_REASON_ASSOC_FAIL: return "association failed";
        case WIFI_REASON_HANDSHAKE_TIMEOUT: return "handshake timeout";
        case WIFI_REASON_CONNECTION_FAIL: return "connection failed";
        case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY: return "no network with compatible security";
        case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD: return "network security below threshold";
        default: return "other";
    }
}

const char *net_diag_security_name(int authmode); /* fwd */
const char *net_diag_security_name(int authmode)
{
    switch (authmode) {
        case WIFI_AUTH_OPEN: return "Open";
        case WIFI_AUTH_WEP: return "WEP";
        case WIFI_AUTH_WPA_PSK: return "WPA";
        case WIFI_AUTH_WPA2_PSK: return "WPA2";
        case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
        case WIFI_AUTH_WPA3_PSK: return "WPA3";
        case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
        case WIFI_AUTH_WAPI_PSK: return "WAPI";
        case WIFI_AUTH_OWE: return "OWE";
        case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise";
        case WIFI_AUTH_WPA3_ENTERPRISE: return "WPA3-Enterprise";
        case WIFI_AUTH_WPA2_WPA3_ENTERPRISE: return "WPA2/WPA3-Enterprise";
        case WIFI_AUTH_WPA_ENTERPRISE: return "WPA-Enterprise";
        default: return "Unknown";
    }
}

static void mac_str(const uint8_t m[6], char *out, size_t cap)
{
    snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void ip4_str(const esp_ip4_addr_t *a, char *out, size_t cap)
{
    if (a->addr == 0) { out[0] = '\0'; return; }
    snprintf(out, cap, IPSTR, IP2STR(a));
}

static void fill_ip_details(esp_netif_t *nif, bool *dhcp, char *ip, char *mask, char *gw, char *dns, char *dns2,
                            char *server, bool *lease_known, uint32_t *lease_s, uint32_t *lease_rem)
{
    *dhcp = true;
    ip[0] = mask[0] = gw[0] = dns[0] = dns2[0] = server[0] = '\0';
    *lease_known = false;
    *lease_s = *lease_rem = 0;
    if (!nif) return;
    esp_netif_dhcp_status_t st;
    if (esp_netif_dhcpc_get_status(nif, &st) == ESP_OK) *dhcp = (st != ESP_NETIF_DHCP_STOPPED);
    esp_netif_ip_info_t info;
    if (esp_netif_get_ip_info(nif, &info) == ESP_OK) {
        ip4_str(&info.ip, ip, 16);
        ip4_str(&info.netmask, mask, 16);
        ip4_str(&info.gw, gw, 16);
    }
    esp_netif_dns_info_t d;
    if (esp_netif_get_dns_info(nif, ESP_NETIF_DNS_MAIN, &d) == ESP_OK && d.ip.type == ESP_IPADDR_TYPE_V4)
        ip4_str(&d.ip.u_addr.ip4, dns, 16);
    if (esp_netif_get_dns_info(nif, ESP_NETIF_DNS_BACKUP, &d) == ESP_OK && d.ip.type == ESP_IPADDR_TYPE_V4)
        ip4_str(&d.ip.u_addr.ip4, dns2, 16);
    if (*dhcp) {
        struct netif *lw = (struct netif *)esp_netif_get_netif_impl(nif);
        struct dhcp *dh = lw ? netif_dhcp_data(lw) : NULL;
        if (dh) {
            if (dh->server_ip_addr.type == IPADDR_TYPE_V4) {
                esp_ip4_addr_t sv = { .addr = ip_2_ip4(&dh->server_ip_addr)->addr };
                ip4_str(&sv, server, 16);
            }
            if (dh->offered_t0_lease) {
                *lease_known = true;
                *lease_s = dh->offered_t0_lease;
                uint32_t used = (uint32_t)dh->lease_used * 60u;
                *lease_rem = used < dh->offered_t0_lease ? dh->offered_t0_lease - used : 0;
            }
        }
    }
}

/* ======================= Per-interface traffic =======================
 * ESP-IDF 5.5.3 does not expose lwIP MIB2 counters. Linker wrappers count the
 * Ethernet frames that each driver exchanges with ESP-NETIF, then pass them on. */
typedef struct {
    uint64_t rx, tx;
    uint32_t rxp, txp;
} if_counters_t;
static if_counters_t s_if[3]; /* Ethernet, Wi-Fi station, setup hotspot */
static portMUX_TYPE s_if_mux = portMUX_INITIALIZER_UNLOCKED;

esp_err_t __real_esp_netif_receive(esp_netif_t *n, void *buffer, size_t len, void *eb);
esp_err_t __real_esp_netif_transmit(esp_netif_t *n, void *data, size_t len);
esp_err_t __real_esp_netif_transmit_wrap(esp_netif_t *n, void *data, size_t len, void *buf);
esp_err_t __wrap_esp_netif_receive(esp_netif_t *n, void *buffer, size_t len, void *eb);
esp_err_t __wrap_esp_netif_transmit(esp_netif_t *n, void *data, size_t len);
esp_err_t __wrap_esp_netif_transmit_wrap(esp_netif_t *n, void *data, size_t len, void *buf);

#ifdef CONFIG_LWIP_IRAM_OPTIMIZATION
#define COUNT_ATTR IRAM_ATTR
#else
#define COUNT_ATTR
#endif

static COUNT_ATTR void count_if(esp_netif_t *n, size_t len, bool tx)
{
    int i;
    if (!n) return;
    if (n == s_eth_netif) i = 0;
    else if (n == s_sta_netif) i = 1;
    else if (n == s_ap_netif) i = 2;
    else return;
    portENTER_CRITICAL_SAFE(&s_if_mux);
    if (tx) { s_if[i].tx += len; s_if[i].txp++; }
    else { s_if[i].rx += len; s_if[i].rxp++; }
    portEXIT_CRITICAL_SAFE(&s_if_mux);
}

COUNT_ATTR esp_err_t __wrap_esp_netif_receive(esp_netif_t *n, void *buffer, size_t len, void *eb)
{
    esp_err_t rc = __real_esp_netif_receive(n, buffer, len, eb);
    if (rc == ESP_OK) count_if(n, len, false);
    return rc;
}

COUNT_ATTR esp_err_t __wrap_esp_netif_transmit(esp_netif_t *n, void *data, size_t len)
{
    esp_err_t rc = __real_esp_netif_transmit(n, data, len);
    if (rc == ESP_OK) count_if(n, len, true);
    return rc;
}

COUNT_ATTR esp_err_t __wrap_esp_netif_transmit_wrap(esp_netif_t *n, void *data, size_t len, void *buf)
{
    esp_err_t rc = __real_esp_netif_transmit_wrap(n, data, len, buf);
    if (rc == ESP_OK) count_if(n, len, true);
    return rc;
}

static void fill_counters(esp_netif_t *nif, uint64_t *rx, uint64_t *tx, uint32_t *rxp, uint32_t *txp)
{
    *rx = *tx = 0; *rxp = *txp = 0;
    if (!nif) return;
    int i = nif == s_eth_netif ? 0 : nif == s_sta_netif ? 1 : nif == s_ap_netif ? 2 : -1;
    if (i < 0) return;
    portENTER_CRITICAL(&s_if_mux);
    *rx = s_if[i].rx; *tx = s_if[i].tx;
    *rxp = s_if[i].rxp; *txp = s_if[i].txp;
    portEXIT_CRITICAL(&s_if_mux);
}

void net_diag_get_status(nd_status_t *out)
{
    memset(out, 0, sizeof(*out));
    b30_net_status_t base;
    network_mgr_get_status(&base);
    snprintf(out->hostname, sizeof(out->hostname), "%s", base.hostname);
    int64_t now = now_us();

    nd_eth_status_t *e = &out->eth;
    e->present = (s_eth != NULL);
    e->link_up = base.eth_link_up;
    e->has_ip = base.eth_has_ip;
    if (s_eth) {
        uint8_t mac[6] = {0};
        if (esp_eth_ioctl(s_eth, ETH_CMD_G_MAC_ADDR, mac) == ESP_OK) mac_str(mac, e->mac, sizeof(e->mac));
        if (e->link_up) {
            eth_speed_t sp;
            eth_duplex_t dx;
            if (esp_eth_ioctl(s_eth, ETH_CMD_G_SPEED, &sp) == ESP_OK &&
                esp_eth_ioctl(s_eth, ETH_CMD_G_DUPLEX_MODE, &dx) == ESP_OK) {
                e->speed_known = true;
                e->speed_mbps = (sp == ETH_SPEED_100M) ? 100 : 10;
                e->full_duplex = (dx == ETH_DUPLEX_FULL);
            }
        }
    }
    fill_ip_details(s_eth_netif, &e->dhcp, e->ip, e->netmask, e->gateway, e->dns, e->dns2, e->dhcp_server,
                    &e->lease_known, &e->lease_s, &e->lease_remaining_s);
    if (!e->has_ip) e->ip[0] = '\0';
    e->link_up_s = (e->link_up && s_eth_up_us) ? (uint32_t)((now - s_eth_up_us) / 1000000) : 0;
    e->link_drops = s_eth_drops;
    e->ip_changes = s_eth_ip_changes;
    fill_counters(s_eth_netif, &e->rx_bytes, &e->tx_bytes, &e->rx_packets, &e->tx_packets);

    nd_wifi_status_t *w = &out->wifi;
    w->sta_configured = s_sta_configured;
    w->ap_active = base.ap_active;
    w->connected = base.wifi_connected;
    wifi_ap_record_t ap;
    if (s_sta_configured && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        w->connected = true;
        snprintf(w->ssid, sizeof(w->ssid), "%s", (const char *)ap.ssid);
        mac_str(ap.bssid, w->bssid, sizeof(w->bssid));
        w->channel = ap.primary;
        w->rssi = ap.rssi;
        w->quality = nc_signal_quality(ap.rssi);
        w->bars = nc_signal_bars(ap.rssi);
        snprintf(w->security, sizeof(w->security), "%s", net_diag_security_name(ap.authmode));
    }
    if (s_sta_netif) {
        uint8_t mac[6] = {0};
        if (esp_netif_get_mac(s_sta_netif, mac) == ESP_OK) mac_str(mac, w->mac, sizeof(w->mac));
    } else if (s_ap_netif) {
        uint8_t mac[6] = {0};
        if (esp_netif_get_mac(s_ap_netif, mac) == ESP_OK) mac_str(mac, w->mac, sizeof(w->mac));
    }
    fill_ip_details(s_sta_netif, &w->dhcp, w->ip, w->netmask, w->gateway, w->dns, w->dns2, w->dhcp_server,
                    &w->lease_known, &w->lease_s, &w->lease_remaining_s);
    if (!w->connected) w->ip[0] = '\0';
    w->connected_s = (w->connected && s_wifi_up_us) ? (uint32_t)((now - s_wifi_up_us) / 1000000) : 0;
    w->disconnects = s_wifi_disconnects;
    w->last_reason = s_wifi_last_reason;
    snprintf(w->last_reason_text, sizeof(w->last_reason_text), "%s", wifi_reason_text(s_wifi_last_reason));
    fill_counters(s_sta_netif ? s_sta_netif : s_ap_netif, &w->rx_bytes, &w->tx_bytes, &w->rx_packets, &w->tx_packets);

    if (e->has_ip && esp_netif_get_default_netif() == s_eth_netif) snprintf(out->active, sizeof(out->active), "ethernet");
    else if (e->has_ip) snprintf(out->active, sizeof(out->active), "ethernet");
    else if (w->connected && w->ip[0]) snprintf(out->active, sizeof(out->active), "wifi");
    else if (w->ap_active) snprintf(out->active, sizeof(out->active), "ap");
    else snprintf(out->active, sizeof(out->active), "none");

    out->dns_ok = s_dns_ok;
    out->dns_check_age_s = s_dns_check_us ? (now - s_dns_check_us) / 1000000 : -1;
    out->dns_failures = s_dns_failures;
    stratum_stats_t st;
    stratum_v1_get_stats(&st);
    out->internet_ok = st.connected || s_dns_ok;
    out->reconnects = s_eth_drops + s_wifi_disconnects;
}

/* ======================= Latency ======================= */

void net_diag_lat_reset(int leg)
{
    if (leg < 0 || leg >= ND_LEGS) return;
    LOCK();
    nc_lat_clear(&s_legs[leg].lat);
    nc_pending_clear(&s_legs[leg].pend);
    s_legs[leg].last_sample_us = 0;
    UNLOCK();
}

void net_diag_lat_submit(int leg, uint32_t id, bool sv2)
{
    (void)sv2;
    if (leg < 0 || leg >= ND_LEGS) return;
    LOCK();
    nc_pending_add(&s_legs[leg].pend, id, now_us());
    UNLOCK();
}

static void lat_record_locked(int leg, int64_t elapsed_us, bool probe)
{
    if (elapsed_us < 0) return;
    nc_lat_add(&s_legs[leg].lat, elapsed_us);
    s_legs[leg].last_is_probe = probe;
    s_legs[leg].last_sample_us = now_us();
    if (probe) s_legs[leg].probes++;
}

void net_diag_lat_reply(int leg, uint32_t id)
{
    if (leg < 0 || leg >= ND_LEGS) return;
    int64_t el = 0;
    LOCK();
    if (nc_pending_take(&s_legs[leg].pend, id, now_us(), &el)) lat_record_locked(leg, el, false);
    UNLOCK();
}

void net_diag_lat_sv2_result(int leg, bool accepted, uint32_t seq)
{
    if (leg < 0 || leg >= ND_LEGS) return;
    int64_t el = 0;
    LOCK();
    bool ok;
    if (accepted) ok = nc_pending_take_batch(&s_legs[leg].pend, seq, now_us(), &el);
    else ok = nc_pending_take(&s_legs[leg].pend, seq, now_us(), &el);
    if (ok) lat_record_locked(leg, el, false);
    UNLOCK();
}

void net_diag_count_tx(int leg, size_t bytes, bool message)
{
    if (leg < 0 || leg >= ND_LEGS) return;
    LOCK();
    s_legs[leg].bytes_tx += bytes;
    if (message) s_legs[leg].msgs_tx++;
    UNLOCK();
}

void net_diag_count_rx(int leg, size_t bytes, bool message)
{
    if (leg < 0 || leg >= ND_LEGS) return;
    LOCK();
    s_legs[leg].bytes_rx += bytes;
    if (message) s_legs[leg].msgs_rx++;
    UNLOCK();
}

void net_diag_get_latency(int leg, nd_pool_latency_t *out)
{
    memset(out, 0, sizeof(*out));
    if (leg < 0 || leg >= ND_LEGS) return;
    LOCK();
    const leg_lat_t *L = &s_legs[leg];
    nc_lat_summary(&L->lat, &out->lat);
    out->last_is_probe = L->last_is_probe;
    out->last_sample_age_s = L->last_sample_us ? (now_us() - L->last_sample_us) / 1000000 : -1;
    out->samples_total = L->lat.total;
    out->probes = L->probes;
    out->spark_n = L->lat.count;
    for (uint8_t i = 0; i < L->lat.count; i++) out->spark[i] = nc_hist_encode_ms(nc_lat_at(&L->lat, i) / 1000.0);
    out->msgs_tx = L->msgs_tx;
    out->msgs_rx = L->msgs_rx;
    out->bytes_tx = L->bytes_tx;
    out->bytes_rx = L->bytes_rx;
    UNLOCK();
}

/* ======================= Wi-Fi scan ======================= */

static SemaphoreHandle_t s_scan_lock = NULL;
static SemaphoreHandle_t s_scan_done = NULL;

static void on_scan_done(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    xSemaphoreGive(s_scan_done);
}

esp_err_t net_diag_wifi_scan(nc_scan_t *out, char *err, size_t err_cap)
{
    memset(out, 0, sizeof(*out));
    if (!s_scan_lock) s_scan_lock = xSemaphoreCreateMutex();
    if (!s_scan_lock || xSemaphoreTake(s_scan_lock, 0) != pdTRUE) {
        snprintf(err, err_cap, "A scan is already running");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t rc = ESP_OK;
    wifi_mode_t mode = WIFI_MODE_NULL;
    bool switched = false;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode == WIFI_MODE_NULL) {
        snprintf(err, err_cap, "Wi-Fi is off");
        rc = ESP_ERR_WIFI_NOT_STARTED;
        goto done;
    }
    if (mode == WIFI_MODE_AP) {
        /* Setup hotspot only: add a station interface for the scan, then go back to AP. */
        if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) {
            snprintf(err, err_cap, "Could not start Wi-Fi scan in setup hotspot mode");
            rc = ESP_FAIL;
            goto done;
        }
        switched = true;
    }
    wifi_scan_config_t sc = { 0 };
    sc.show_hidden = true;
    sc.scan_type = WIFI_SCAN_TYPE_ACTIVE;
    /* Short dwell times keep an active connection's interruption small. */
    sc.scan_time.active.min = 40;
    sc.scan_time.active.max = 100;
    if (!s_scan_done) {
        s_scan_done = xSemaphoreCreateBinary();
        if (s_scan_done && esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, on_scan_done, NULL) != ESP_OK) {
            vSemaphoreDelete(s_scan_done);
            s_scan_done = NULL;
        }
        if (!s_scan_done) {
            snprintf(err, err_cap, "Could not prepare Wi-Fi scan");
            rc = ESP_ERR_NO_MEM;
            goto restore;
        }
    }
    xSemaphoreTake(s_scan_done, 0);
    esp_wifi_clear_ap_list();
    rc = esp_wifi_scan_start(&sc, false);
    if (rc != ESP_OK) {
        snprintf(err, err_cap, rc == ESP_ERR_WIFI_STATE ? "Wi-Fi is busy connecting, try again in a moment" : "Could not start scan");
        goto restore;
    }
    {
        uint16_t n = 0;
        if (xSemaphoreTake(s_scan_done, pdMS_TO_TICKS(12000)) != pdTRUE) {
            esp_wifi_scan_stop();
            esp_wifi_clear_ap_list();
            snprintf(err, err_cap, "Scan timed out");
            rc = ESP_ERR_TIMEOUT;
            goto restore;
        }
        rc = esp_wifi_scan_get_ap_num(&n);
        if (rc != ESP_OK) {
            esp_wifi_clear_ap_list();
            snprintf(err, err_cap, "Could not read Wi-Fi scan results");
            goto restore;
        }
        if (n > 64) n = 64;
        wifi_ap_record_t *recs = n ? calloc(n, sizeof(wifi_ap_record_t)) : NULL;
        if (n && !recs) {
            esp_wifi_clear_ap_list();
            snprintf(err, err_cap, "Out of memory");
            rc = ESP_ERR_NO_MEM;
            goto restore;
        }
        uint16_t got = n;
        if (n && esp_wifi_scan_get_ap_records(&got, recs) != ESP_OK) got = 0;
        for (uint16_t i = 0; i < got; i++) {
            char ssid[33];
            memcpy(ssid, recs[i].ssid, 32);
            ssid[32] = '\0';
            nc_scan_add(out, ssid, recs[i].rssi, recs[i].primary, net_diag_security_name(recs[i].authmode),
                        recs[i].authmode == WIFI_AUTH_OPEN);
        }
        free(recs);
        esp_wifi_clear_ap_list();
        nc_scan_sort(out);
    }
restore:
    if (switched) esp_wifi_set_mode(WIFI_MODE_AP);
done:
    xSemaphoreGive(s_scan_lock);
    return rc;
}

/* ======================= Time ======================= */

#define TIME_NVS_NS "costean_b30"

static void time_load(void)
{
    nc_time_defaults(&s_time);
    nvs_handle_t h;
    if (nvs_open(TIME_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len;
        len = sizeof(s_time.ntp1); if (nvs_get_str(h, "ntp1", s_time.ntp1, &len) != ESP_OK) snprintf(s_time.ntp1, sizeof(s_time.ntp1), "pool.ntp.org");
        len = sizeof(s_time.ntp2); if (nvs_get_str(h, "ntp2", s_time.ntp2, &len) != ESP_OK) s_time.ntp2[0] = '\0';
        len = sizeof(s_time.zone); if (nvs_get_str(h, "tz_zone", s_time.zone, &len) != ESP_OK) snprintf(s_time.zone, sizeof(s_time.zone), "UTC");
        len = sizeof(s_time.tz); if (nvs_get_str(h, "tz_rule", s_time.tz, &len) != ESP_OK) snprintf(s_time.tz, sizeof(s_time.tz), "UTC0");
        nvs_close(h);
    }
    if (nc_time_validate(&s_time)) nc_time_defaults(&s_time);
}

static void time_apply_tz(void)
{
    if (!nc_tz_parse(s_time.tz, &s_tz)) {
        nc_tz_parse("UTC0", &s_tz);
    }
    setenv("TZ", s_time.tz, 1);
    tzset();
}

static void sntp_cb(struct timeval *tv)
{
    s_last_sync = tv ? (int64_t)tv->tv_sec : (int64_t)time(NULL);
    s_synced = true;
    ESP_LOGI(TAG, "Time synchronized via NTP");
}

static void sntp_start(void)
{
    esp_netif_sntp_deinit();
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_time.ntp1);
    cfg.sync_cb = sntp_cb;
    cfg.smooth_sync = false;
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 1
    if (s_time.ntp2[0]) {
        cfg.num_of_servers = 2;
        cfg.servers[1] = s_time.ntp2;
    }
#endif
    esp_netif_sntp_init(&cfg);
}

void net_diag_time_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    time_load();
    time_apply_tz();
    sntp_start();
    ESP_LOGI(TAG, "Time: NTP %s%s%s, zone %s (%s)", s_time.ntp1, s_time.ntp2[0] ? ", " : "", s_time.ntp2,
             s_time.zone, s_time.tz);
}

void net_diag_time_get(nc_time_cfg_t *out) { *out = s_time; }

esp_err_t net_diag_time_set(const nc_time_cfg_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(TIME_NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, "ntp1", cfg->ntp1);
    if (err == ESP_OK) err = nvs_set_str(h, "ntp2", cfg->ntp2);
    if (err == ESP_OK) err = nvs_set_str(h, "tz_zone", cfg->zone);
    if (err == ESP_OK) err = nvs_set_str(h, "tz_rule", cfg->tz);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) return err;
    bool ntp_changed = strcmp(cfg->ntp1, s_time.ntp1) || strcmp(cfg->ntp2, s_time.ntp2);
    LOCK();
    s_time = *cfg;
    time_apply_tz();
    UNLOCK();
    if (ntp_changed) sntp_start();
    event_log_record(EV_INFO, EV_CAT_SYSTEM, "Time settings saved: NTP %s, zone %s", s_time.ntp1, s_time.zone);
    return ESP_OK;
}

int32_t net_diag_tz_offset_now(const char **abbr)
{
    int64_t w = wall_now();
    return nc_tz_offset(&s_tz, w ? w : 0, abbr);
}

void net_diag_tz_get(nc_tz_t *out)
{
    LOCK();
    *out = s_tz;
    UNLOCK();
}

void net_diag_format_local(int64_t epoch, char *out, size_t cap)
{
    nc_tz_format(&s_tz, epoch, out, cap);
}

bool net_diag_time_synced(void) { return s_synced || wall_now() != 0; }
int64_t net_diag_last_sync(void) { return s_last_sync; }

/* ======================= Background sampler ======================= */

nc_history_t *net_diag_history(void);
nc_history_t *net_diag_history(void) { return s_hist; }
SemaphoreHandle_t net_diag_lock(void);
SemaphoreHandle_t net_diag_lock(void) { return s_lock; }

/* TCP connect RTT probe to a pool, on its own socket. */
static bool tcp_probe_ms(const char *host, uint16_t port, double *ms)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    char ps[8];
    snprintf(ps, sizeof(ps), "%u", (unsigned)port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) return false;
    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return false; }
    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int64_t t0 = now_us();
    int rc = connect(fd, res->ai_addr, res->ai_addrlen);
    int64_t t1 = now_us();
    freeaddrinfo(res);
    close(fd);
    if (rc != 0) return false;
    *ms = (t1 - t0) / 1000.0;
    return true;
}

static bool dns_check(const char *host)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, "80", &hints, &res) != 0 || !res) return false;
    freeaddrinfo(res);
    return true;
}

static void sampler_task(void *arg)
{
    (void)arg;
    int64_t last_hist_us = 0;
    int64_t last_dns_us = 0;
    vTaskDelay(pdMS_TO_TICKS(15000));
    for (;;) {
        int64_t now = now_us();
        stratum_stats_t *st = calloc(1, sizeof(stratum_stats_t));
        if (!st) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
        stratum_v1_get_stats(st);

        if (!last_dns_us || now - last_dns_us >= 60000000LL) {
            last_dns_us = now;
            const char *host = st->pools[0].host[0] ? st->pools[0].host : s_time.ntp1;
            bool ok = dns_check(host);
            s_dns_check_us = now_us();
            if (!ok) s_dns_failures++;
            if (ok != s_dns_ok && s_dns_check_us) {
                if (!ok) event_log_record(EV_WARN, EV_CAT_NETWORK, "DNS lookup failed for %s", host);
                else if (s_dns_failures) event_log_record(EV_INFO, EV_CAT_NETWORK, "DNS lookups working again (%s)", host);
            }
            s_dns_ok = ok;
        }

        /* Lightweight RTT probe when a pool has not answered a share in the last 60 s. */
        uint8_t probe_mask = 0;
        double probe_ms[ND_LEGS] = {0};
        for (int i = 0; i < ND_LEGS; i++) {
            if (st->pools[i].slot_index < 0 || !st->pools[i].host[0]) continue;
            if (st->pools[i].state != PF_ST_CONNECTED && st->pools[i].state != PF_ST_PROBING) continue;
            bool stale;
            LOCK();
            stale = !s_legs[i].last_sample_us || now - s_legs[i].last_sample_us >= 60000000LL ||
                    (s_legs[i].last_is_probe && now - s_legs[i].last_sample_us >= 55000000LL);
            UNLOCK();
            if (!stale) continue;
            double ms = 0;
            if (tcp_probe_ms(st->pools[i].host, st->pools[i].port, &ms)) {
                LOCK();
                lat_record_locked(i, (int64_t)(ms * 1000.0), true);
                UNLOCK();
                probe_mask |= (uint8_t)(1u << i);
                probe_ms[i] = ms;
            }
        }
        (void)probe_ms;

        if (s_hist && (!last_hist_us || now - last_hist_us >= (int64_t)NC_HIST_INTERVAL * 1000000LL)) {
            last_hist_us = now;
            nc_hist_sample_t sm;
            memset(&sm, 0, sizeof(sm));
            sm.uptime_s = (uint32_t)(now / 1000000);
            sm.rssi = INT8_MIN;
            wifi_ap_record_t ap;
            if (s_sta_configured && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) sm.rssi = ap.rssi;
            sm.probe_mask = probe_mask;
            LOCK();
            for (int i = 0; i < ND_LEGS; i++) {
                nc_lat_summary_t sum;
                nc_lat_summary(&s_legs[i].lat, &sum);
                bool fresh = s_legs[i].last_sample_us && now - s_legs[i].last_sample_us < 180000000LL;
                sm.lat[i] = (sum.count && fresh) ? nc_hist_encode_ms(sum.last_ms) : NC_NO_LAT;
                if (s_legs[i].last_is_probe) sm.probe_mask |= (uint8_t)(1u << i);
            }
            nc_hist_push(s_hist, &sm);
            UNLOCK();
        }
        free(st);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void net_diag_start(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_hist) s_hist = calloc(1, sizeof(nc_history_t));
    if (xTaskCreate(sampler_task, "net_diag", 6144, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "Could not start network diagnostics task");
    }
}
