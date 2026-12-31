#include "network_mgr.h"
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
#include "board_b30.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_eth.h"
#include "esp_eth_mac_spi.h"
#include "esp_eth_phy.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "event_log.h"
#include "esp_log.h"
#include "lwip/ip4_addr.h"
#include <string.h>
#include <stdio.h>
#include "net_diag.h"

static const char *TAG = "net_mgr";

static b30_net_status_t s_net;
static esp_netif_t *s_eth_netif = NULL;
static esp_netif_t *s_sta_netif = NULL;
static esp_netif_t *s_ap_netif  = NULL;
static portMUX_TYPE s_join_mux = portMUX_INITIALIZER_UNLOCKED;
static setup_join_t s_seq;
static volatile bool s_sta_active = false;
static volatile bool s_sta_associated = false;
static volatile bool s_ap_started_event = false;
static uint32_t net_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool s_sta_wanted = false; /* a saved Wi-Fi network exists (or was entered in setup) */

static void apply_ip_cfg(esp_netif_t *netif, const b30_ip_cfg_t *ipcfg, const char *hostname)
{
    if (!netif) return;
    if (hostname && hostname[0]) {
        esp_netif_set_hostname(netif, hostname);
    }
    if (!ipcfg || ipcfg->dhcp || ipcfg->ip[0] == '\0') {
        return; /* DHCP is default */
    }
    esp_netif_dhcpc_stop(netif);
    esp_netif_ip_info_t info;
    memset(&info, 0, sizeof(info));
    esp_netif_str_to_ip4(ipcfg->ip, &info.ip);
    esp_netif_str_to_ip4(ipcfg->netmask[0] ? ipcfg->netmask : "255.255.255.0", &info.netmask);
    esp_netif_str_to_ip4(ipcfg->gateway[0] ? ipcfg->gateway : ipcfg->ip, &info.gw);
    esp_netif_set_ip_info(netif, &info);

    if (ipcfg->dns[0]) {
        esp_netif_dns_info_t dns;
        memset(&dns, 0, sizeof(dns));
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        esp_netif_str_to_ip4(ipcfg->dns, &dns.ip.u_addr.ip4);
        esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_net.eth_ip, sizeof(s_net.eth_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_net.eth_has_ip = true;
        net_diag_note_eth_ip();
        ESP_LOGI(TAG, "Ethernet (W5500) IP: %s", s_net.eth_ip);
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Ethernet got IP %s", s_net.eth_ip);
    } else if (id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        snprintf(s_net.wifi_ip, sizeof(s_net.wifi_ip), IPSTR, IP2STR(&ev->ip_info.ip));
        s_net.wifi_connected = true;
        portENTER_CRITICAL(&s_join_mux);
        setup_join_on_ip(&s_seq);
        portEXIT_CRITICAL(&s_join_mux);
        net_diag_note_wifi_ip();
        ESP_LOGI(TAG, "Wi-Fi STA IP: %s", s_net.wifi_ip);
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Wi-Fi got IP %s", s_net.wifi_ip);
    }
}

static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == ETHERNET_EVENT_CONNECTED) {
        s_net.eth_link_up = true;
        net_diag_note_eth_link(true);
        ESP_LOGI(TAG, "W5500 link UP");
        event_log_record(EV_INFO, EV_CAT_NETWORK, "Ethernet link up");
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        s_net.eth_link_up = false;
        s_net.eth_has_ip = false;
        s_net.eth_ip[0] = '\0';
        net_diag_note_eth_link(false);
        ESP_LOGW(TAG, "W5500 link DOWN");
        event_log_record(EV_WARN, EV_CAT_NETWORK, "Ethernet link down");
    }
}

static bool join_owns(void)
{
    portENTER_CRITICAL(&s_join_mux);
    bool owns = setup_join_owns_station(&s_seq);
    portEXIT_CRITICAL(&s_join_mux);
    return owns;
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WIFI_EVENT_AP_START) {
        s_ap_started_event = true;
    } else if (id == WIFI_EVENT_STA_START) {
        if (s_sta_wanted && !join_owns()) {
            s_sta_active = true;
            esp_wifi_connect();
        }
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *c = (const wifi_event_sta_connected_t *)data;
        char ssid[33] = {0};
        if (c) memcpy(ssid, c->ssid, c->ssid_len > 32 ? 32 : c->ssid_len);
        s_sta_associated = true;
        s_sta_active = true;
        portENTER_CRITICAL(&s_join_mux);
        setup_join_on_associated(&s_seq, ssid);
        portEXIT_CRITICAL(&s_join_mux);
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = (const wifi_event_sta_disconnected_t *)data;
        net_diag_note_wifi_disconnect(d ? d->reason : 0, s_net.wifi_connected);
        if (s_net.wifi_connected) event_log_record(EV_WARN, EV_CAT_NETWORK, "Wi-Fi disconnected");
        s_net.wifi_connected = false;
        s_net.wifi_ip[0] = '\0';
        s_sta_associated = false;
        s_sta_active = false;
        portENTER_CRITICAL(&s_join_mux);
        setup_join_on_disconnected(&s_seq, net_ms(), d ? d->reason : 0);
        bool owns = setup_join_owns_station(&s_seq);
        portEXIT_CRITICAL(&s_join_mux);
        if (!owns && s_sta_wanted) {
            s_sta_active = true;
            esp_wifi_connect();
        }
    }
}

void network_mgr_join_begin(const char *ssid, bool secured)
{
    portENTER_CRITICAL(&s_join_mux);
    bool associated = s_sta_associated || s_net.wifi_connected;
    bool active = s_sta_active || associated || s_seq.phase == SJ_DISCONNECTING;
    setup_join_begin(&s_seq, net_ms(), ssid, secured, active, associated);
    portEXIT_CRITICAL(&s_join_mux);
    s_sta_wanted = true;
    if (active && esp_wifi_disconnect() != ESP_OK && !associated) {
        portENTER_CRITICAL(&s_join_mux);
        if (s_seq.phase == SJ_DISCONNECTING) s_seq.phase = SJ_READY;
        portEXIT_CRITICAL(&s_join_mux);
    }
}

void network_mgr_join_get(setup_join_t *out)
{
    portENTER_CRITICAL(&s_join_mux);
    setup_join_tick(&s_seq, net_ms());
    *out = s_seq;
    portEXIT_CRITICAL(&s_join_mux);
}

void network_mgr_join_start_new(const wifi_config_t *sta, const b30_ip_cfg_t *ip)
{
    esp_netif_t *n = s_sta_netif;
    if (n && ip) {
        if (ip->dhcp) {
            esp_err_t e = esp_netif_dhcpc_start(n);
            if (e != ESP_OK && e != (ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED))
                ESP_LOGW(TAG, "Could not start Wi-Fi DHCP: %s", esp_err_to_name(e));
        } else {
            apply_ip_cfg(n, ip, NULL);
        }
    }
    s_net.wifi_connected = false;
    s_net.wifi_ip[0] = '\0';
    portENTER_CRITICAL(&s_join_mux);
    setup_join_connect_issued(&s_seq, true);
    s_sta_active = true;
    portEXIT_CRITICAL(&s_join_mux);

    esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, (wifi_config_t *)sta);
    if (e == ESP_OK) e = esp_wifi_connect();
    if (e != ESP_OK) {
        s_sta_active = false;
        portENTER_CRITICAL(&s_join_mux);
        setup_join_connect_issued(&s_seq, false);
        portEXIT_CRITICAL(&s_join_mux);
    }
}

void network_mgr_join_retry(void)
{
    portENTER_CRITICAL(&s_join_mux);
    bool retry = s_seq.phase == SJ_CONNECTING && s_seq.retry &&
                 (uint32_t)(net_ms() - s_seq.last_fail_ms) >= SETUP_JOIN_RETRY_MS;
    if (retry) {
        s_seq.retry = false;
        s_sta_active = true;
    }
    portEXIT_CRITICAL(&s_join_mux);
    if (retry && esp_wifi_connect() != ESP_OK) {
        portENTER_CRITICAL(&s_join_mux);
        s_sta_active = false;
        if (s_seq.phase == SJ_CONNECTING) {
            s_seq.retry = true;
            s_seq.last_fail_ms = net_ms();
        }
        portEXIT_CRITICAL(&s_join_mux);
    }
}

void network_mgr_join_failed(void)
{
    if (s_sta_active) esp_wifi_disconnect();
    s_sta_active = false;
}

/* If setup closes after a failed join, resume trying the saved Wi-Fi network. */
void network_mgr_join_release(void)
{
    portENTER_CRITICAL(&s_join_mux);
    bool failed = s_seq.phase == SJ_FAILED;
    if (failed) s_seq.phase = SJ_IDLE;
    portEXIT_CRITICAL(&s_join_mux);
    if (failed && s_sta_wanted) {
        if (!s_sta_active) {
            s_sta_active = true;
            esp_wifi_connect();
        }
    }
}

bool network_mgr_take_ap_started(void)
{
    bool v = s_ap_started_event;
    s_ap_started_event = false;
    return v;
}

static void init_w5500(const b30_config_t *cfg)
{
    gpio_install_isr_service(0);
    spi_bus_config_t buscfg = {
        .mosi_io_num = B30_ETH_MOSI_GPIO,
        .miso_io_num = B30_ETH_MISO_GPIO,
        .sclk_io_num = B30_ETH_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    esp_err_t err = spi_bus_initialize(B30_ETH_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "W5500 SPI3 init failed: 0x%x", err);
        return;
    }

    spi_device_interface_config_t devcfg = {
        .mode = 0,
        .clock_speed_hz = B30_ETH_SPI_CLOCK_HZ,
        .spics_io_num = B30_ETH_CS_GPIO,
        .queue_size = 20,
    };
    eth_w5500_config_t w5500_cfg = ETH_W5500_DEFAULT_CONFIG(B30_ETH_SPI_HOST, &devcfg);
    w5500_cfg.int_gpio_num = B30_ETH_INT_GPIO;
    w5500_cfg.poll_period_ms = 20;

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.reset_gpio_num = B30_ETH_RST_GPIO;

    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phy_cfg);
    if (!mac || !phy) {
        ESP_LOGW(TAG, "W5500 MAC/PHY creation failed");
        return;
    }

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth_handle = NULL;
    if (esp_eth_driver_install(&eth_cfg, &eth_handle) != ESP_OK) {
        ESP_LOGW(TAG, "W5500 driver install failed");
        return;
    }

    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    s_eth_netif = esp_netif_new(&ncfg);
    apply_ip_cfg(s_eth_netif, &cfg->eth_ip, cfg->hostname);
    esp_netif_attach(s_eth_netif, esp_eth_new_netif_glue(eth_handle));
    esp_eth_start(eth_handle);
    net_diag_set_eth(eth_handle, s_eth_netif);
    ESP_LOGI(TAG, "W5500 SPI3 Ethernet started (MOSI=%d MISO=%d SCLK=%d CS=%d INT=%d, %s)",
             B30_ETH_MOSI_GPIO, B30_ETH_MISO_GPIO, B30_ETH_SCLK_GPIO,
             B30_ETH_CS_GPIO, B30_ETH_INT_GPIO, cfg->eth_ip.dhcp ? "DHCP" : cfg->eth_ip.ip);
}


bool network_mgr_sta_wanted(void) { return s_sta_wanted; }
void network_mgr_set_sta_wanted(bool wanted) { s_sta_wanted = wanted; }
void network_mgr_note_ap(bool active, const char *ssid)
{
    s_net.ap_active = active;
    snprintf(s_net.ap_ssid, sizeof(s_net.ap_ssid), "%s", active && ssid ? ssid : "");
}
esp_netif_t *network_mgr_ap_netif(void) { return s_ap_netif; }
esp_netif_t *network_mgr_sta_netif(void) { return s_sta_netif; }

static void init_wifi(const b30_config_t *cfg)
{
    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));

    /* both interfaces exist from the start so the setup network can run as APSTA
     * (Wi-Fi scan and joining the user's network while the setup AP is up). */
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    apply_ip_cfg(s_sta_netif, &cfg->wifi_ip, cfg->hostname);
    s_sta_wanted = cfg->wifi_ssid[0] != '\0';
    if (s_sta_wanted) {
        wifi_config_t sta = { 0 };
        strncpy((char *)sta.sta.ssid, cfg->wifi_ssid, sizeof(sta.sta.ssid) - 1);
        strncpy((char *)sta.sta.password, cfg->wifi_pass, sizeof(sta.sta.password) - 1);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
        ESP_LOGI(TAG, "Wi-Fi STA connecting to '%s' (%s)",
                 cfg->wifi_ssid, cfg->wifi_ip.dhcp ? "DHCP" : cfg->wifi_ip.ip);
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_LOGI(TAG, "No Wi-Fi saved; setup manager decides whether to open the setup network");
    }
    ESP_ERROR_CHECK(esp_wifi_start());
}

esp_err_t network_mgr_init(const b30_config_t *cfg)
{
    memset(&s_net, 0, sizeof(s_net));
    strncpy(s_net.hostname, cfg->hostname, sizeof(s_net.hostname) - 1);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_ip_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));

    init_w5500(cfg);
    init_wifi(cfg);
    net_diag_set_wifi(s_sta_netif, s_ap_netif, cfg->wifi_ssid[0] != '\0');

    net_diag_time_init(); /* loads NTP servers + time zone from NVS and starts SNTP */
    return ESP_OK;
}

void network_mgr_get_status(b30_net_status_t *out)
{
    if (out) *out = s_net;
}
