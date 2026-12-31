/* Costean OS B30: Wi-Fi setup network (Costean_XXXX), captive portal, button, setup join. */
#pragma once
#include "config_store.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SETUP_JOIN_IDLE = 0,
    SETUP_JOIN_CONNECTING,
    SETUP_JOIN_CONNECTED,
    SETUP_JOIN_FAILED,
} setup_join_state_t;

typedef struct {
    bool active;
    char ssid[20];
    int clients;
    int seconds_left;       /* -1 = stays on (only way to reach the miner) */
    const char *source;     /* boot / button / web */
    bool eth_ok;
    char eth_ip[20];
    bool wifi_ok;
    char wifi_ip[20];
    char saved_ssid[65];
    bool saved_pass_set;
    setup_join_state_t join;
    char join_ssid[33];
    char join_ip[20];
    const char *join_error;
} setup_status_t;

typedef enum { SETUP_LCD_NONE = 0, SETUP_LCD_SETUP, SETUP_LCD_CONNECTED } setup_lcd_t;

/* Starts the setup task (state machine, button on GPIO0, captive DNS). Call after network_mgr_init. */
esp_err_t setup_mgr_start(b30_config_t *cfg);

void setup_mgr_get_status(setup_status_t *out);
esp_err_t setup_mgr_request_start(void);
esp_err_t setup_mgr_request_stop(void);

/* Save Wi-Fi credentials and try to join, without a reboot. Never logs the password. */
esp_err_t setup_mgr_join(const char *ssid, const char *pass, bool hidden, const b30_ip_cfg_t *ip);

/* What the setup feature wants on the LCD (Block Found and faults still win). */
setup_lcd_t setup_mgr_lcd(char *ssid, size_t ssid_cap, uint32_t *elapsed_ms, char *eth_ip, size_t eth_cap,
                         char *ip, size_t ip_cap, bool *ethernet);

/* True when a setup client has a DHCP lease; phone_ip receives its address or "". */
bool setup_mgr_lcd_step2(char *phone_ip, size_t cap);
