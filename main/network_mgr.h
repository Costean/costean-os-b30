#pragma once
#include "config_store.h"
#include "esp_err.h"
#include <stdbool.h>
#include "esp_netif_types.h"
#include "setup_core.h"
#include "esp_wifi_types.h"

typedef struct {
    bool eth_link_up;
    bool eth_has_ip;
    char eth_ip[20];
    bool wifi_connected;
    char wifi_ip[20];
    bool ap_active;
    char ap_ssid[32];
    char hostname[32];
} b30_net_status_t;

/* Starts BOTH W5500 SPI3 Ethernet and Wi-Fi STA (or AP fallback) with independent DHCP/static IP */
esp_err_t network_mgr_init(const b30_config_t *cfg);
void network_mgr_get_status(b30_net_status_t *out);

/* setup network support */
bool network_mgr_sta_wanted(void);
void network_mgr_set_sta_wanted(bool wanted);
void network_mgr_note_ap(bool active, const char *ssid);
esp_netif_t *network_mgr_ap_netif(void);
esp_netif_t *network_mgr_sta_netif(void);

void network_mgr_join_begin(const char *ssid, bool secured);
void network_mgr_join_get(setup_join_t *out);
void network_mgr_join_start_new(const wifi_config_t *sta, const b30_ip_cfg_t *ip);
void network_mgr_join_retry(void);
void network_mgr_join_failed(void);
void network_mgr_join_release(void);
bool network_mgr_take_ap_started(void);
