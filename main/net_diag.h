/* Costean OS B30: Network tab diagnostics.
 * Live interface status, Wi-Fi scan, pool connection test, pool latency statistics,
 * traffic counters, 1-hour RSSI/latency history and NTP / time-zone settings. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_netif.h"
#include "esp_eth.h"
#include "net_core.h"

#define ND_LEGS 3

typedef struct {
    bool present;            /* driver installed */
    bool link_up;
    bool has_ip;
    bool dhcp;
    bool speed_known;
    int speed_mbps;
    bool full_duplex;
    char mac[18];
    char ip[16], netmask[16], gateway[16], dns[16], dns2[16];
    char dhcp_server[16];
    bool lease_known;
    uint32_t lease_s, lease_remaining_s;
    uint32_t link_up_s;      /* seconds the current link has been up */
    uint32_t link_drops;     /* link-down events since boot */
    uint32_t ip_changes;
    uint64_t rx_bytes, tx_bytes;
    uint32_t rx_packets, tx_packets;
} nd_eth_status_t;

typedef struct {
    bool sta_configured;     /* a Wi-Fi network is saved (STA mode) */
    bool ap_active;          /* setup hotspot */
    bool connected;
    char ssid[33];
    char bssid[18];
    uint8_t channel;
    int rssi;
    int quality;
    int bars;
    char security[24];
    char mac[18];
    bool dhcp;
    char ip[16], netmask[16], gateway[16], dns[16], dns2[16];
    char dhcp_server[16];
    bool lease_known;
    uint32_t lease_s, lease_remaining_s;
    uint32_t connected_s;
    uint32_t disconnects;
    uint8_t last_reason;
    char last_reason_text[48];
    uint64_t rx_bytes, tx_bytes;
    uint32_t rx_packets, tx_packets;
} nd_wifi_status_t;

typedef struct {
    char active[12];         /* "ethernet", "wifi", "ap", "none" */
    char hostname[33];
    nd_eth_status_t eth;
    nd_wifi_status_t wifi;
    bool dns_ok;
    bool internet_ok;        /* a pool connection or DNS lookup succeeded recently */
    int64_t dns_check_age_s; /* -1 = never checked */
    uint32_t dns_failures;
    uint32_t reconnects;     /* network reconnects since boot (Ethernet + Wi-Fi) */
} nd_status_t;

typedef struct {
    bool configured;
    bool connected;
    char role[16];
    char label[32];
    char host[128];
    uint16_t port;
    uint8_t protocol;
    nc_lat_summary_t lat;
    bool last_is_probe;
    int64_t last_sample_age_s;   /* -1 = none */
    uint32_t samples_total;
    uint32_t probes;
    uint16_t spark[NC_LAT_CAP];  /* oldest first, ms */
    uint8_t spark_n;
    uint32_t msgs_tx, msgs_rx;
    uint64_t bytes_tx, bytes_rx;
} nd_pool_latency_t;

/* Called from network_mgr */
void net_diag_set_eth(esp_eth_handle_t eth, esp_netif_t *netif);
void net_diag_set_wifi(esp_netif_t *sta, esp_netif_t *ap, bool sta_configured);
void net_diag_note_eth_link(bool up);
void net_diag_note_eth_ip(void);
void net_diag_note_wifi_ip(void);
void net_diag_note_wifi_disconnect(uint8_t reason, bool was_connected);
void net_diag_time_init(void);

/* Starts the background sampler (history, DNS reachability, latency probes). */
void net_diag_start(void);
void net_diag_get_status(nd_status_t *out);

/* Latency hooks called from the Stratum client. leg 0..2. */
void net_diag_lat_reset(int leg);
void net_diag_lat_submit(int leg, uint32_t id, bool sv2);
void net_diag_lat_reply(int leg, uint32_t id);
void net_diag_lat_sv2_result(int leg, bool accepted, uint32_t seq);
void net_diag_count_tx(int leg, size_t bytes, bool message);
void net_diag_count_rx(int leg, size_t bytes, bool message);
void net_diag_get_latency(int leg, nd_pool_latency_t *out);

/* Wi-Fi scan. Blocking, runs in the HTTP server task. Returns ESP_OK or an error;
 * err text is written to err. Result list is heap allocated by the caller. */
esp_err_t net_diag_wifi_scan(nc_scan_t *out, char *err, size_t err_cap);

/* Time settings */
void net_diag_time_get(nc_time_cfg_t *out);
esp_err_t net_diag_time_set(const nc_time_cfg_t *cfg);
int32_t net_diag_tz_offset_now(const char **abbr);
void net_diag_tz_get(nc_tz_t *out);
void net_diag_format_local(int64_t epoch, char *out, size_t cap);
bool net_diag_time_synced(void);
int64_t net_diag_last_sync(void);
