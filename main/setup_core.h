/* Costean OS B30: Wi-Fi setup mode, pure logic (host-testable, no ESP-IDF calls). */
#pragma once
#include "config_store.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SETUP_SSID_MAX        16
#define SETUP_AP_IP           "192.168.4.1"
#define SETUP_TIMEOUT_MS      (15u * 60u * 1000u)  /* auto-close when another way in exists */
#define SETUP_SUCCESS_HOLD_MS (20u * 1000u)       /* keep AP up after a join so the phone can read the result */
#define SETUP_LCD_SUCCESS_MS  (120u * 1000u)      /* "Connected" screen time */
#define SETUP_BOOT_WAIT_MS    20000u  /* wait this long at boot for Ethernet to link and get a lease */
#define SETUP_BOOT_LEASE_MS   45000u  /* link up but no lease yet: keep waiting up to this long */

/* Button: short click = 50 ms .. 2 s, debounced. Longer presses are ignored (no long-press action). */
#define SETUP_BTN_DEBOUNCE_MS 30u
#define SETUP_BTN_MIN_MS      50u
#define SETUP_BTN_MAX_MS      2000u

/* "Costean_XXXX" from the last two MAC bytes, uppercase hex. out needs SETUP_SSID_MAX bytes. */
void setup_format_ssid(const uint8_t mac[6], char *out, size_t cap);

/* Wi-Fi QR payload "WIFI:S:<ssid>;T:nopass;;" with \ ; , : " escaped by a backslash.
 * Returns the length written (excluding NUL), or 0 if it does not fit. */
size_t setup_wifi_qr_text(const char *ssid, char *out, size_t cap);

/* Captive-portal path classification (query string ignored). */
typedef enum {
    SETUP_PATH_OTHER = 0,   /* normal routing */
    SETUP_PATH_PORTAL,      /* OS connectivity check: redirect to the setup page */
    SETUP_PATH_SETUP_PAGE,  /* /setup */
} setup_path_t;
setup_path_t setup_classify_path(const char *uri);

/* True if a client on the setup AP may use this method + path. method: "GET"/"POST"/... */
bool setup_ap_path_allowed(const char *method, const char *uri);

/* ---------------- setup-mode state machine ---------------- */
typedef enum {
    SETUP_SRC_BOOT = 0,
    SETUP_SRC_BUTTON,
    SETUP_SRC_WEB,
} setup_source_t;

typedef enum {
    SETUP_EV_NONE = 0,
    SETUP_EV_STARTED,
    SETUP_EV_STOPPED_USER,
    SETUP_EV_CLOSED_JOINED,   /* miner joined the user's Wi-Fi */
    SETUP_EV_CLOSED_TIMEOUT,  /* 15 min while Ethernet/Wi-Fi gave another way in */
} setup_event_t;

typedef struct {
    bool active;
    bool boot_checked;        /* boot decision made */
    bool success_pending;     /* joined, waiting SETUP_SUCCESS_HOLD_MS before closing the AP */
    uint32_t started_ms;
    uint32_t success_ms;
    bool other_access;        /* last seen: Ethernet or Wi-Fi gives another way in */
    uint32_t other_since_ms;  /* when other_access became true (or when setup started with it) */
    setup_source_t source;
    /* LCD "Connected" screen */
    bool lcd_success;
    uint32_t lcd_success_ms;
    char lcd_ip[20];
    bool lcd_eth;             /* the Connected screen is for Ethernet */
    bool eth_seen_ok;         /* Ethernet had an IP at some point */
} setup_sm_t;

typedef struct {
    bool saved_wifi;     /* a Wi-Fi network is saved */
    bool eth_link;       /* Ethernet cable link up */
    bool eth_ok;         /* Ethernet has an IP */
    bool wifi_ok;        /* station connected with an IP */
    char eth_ip[20];     /* Ethernet IP when eth_ok */
} setup_inputs_t;

void setup_sm_init(setup_sm_t *s);
/* Call periodically (e.g. every 500 ms) with the current time. Handles the boot decision and auto-close. */
setup_event_t setup_sm_tick(setup_sm_t *s, uint32_t now_ms, const setup_inputs_t *in);
/* Short button click: toggles. */
setup_event_t setup_sm_button(setup_sm_t *s, uint32_t now_ms, const setup_inputs_t *in);
setup_event_t setup_sm_start(setup_sm_t *s, uint32_t now_ms, const setup_inputs_t *in, setup_source_t src);
setup_event_t setup_sm_stop(setup_sm_t *s);
/* The miner joined the Wi-Fi entered on the setup page. */
void setup_sm_joined(setup_sm_t *s, uint32_t now_ms, const char *ip);
/* Seconds left before auto-close, or -1 when it will not close by itself. */
int setup_sm_seconds_left(const setup_sm_t *s, uint32_t now_ms);
/* True while the LCD should show the setup screen. */
bool setup_sm_lcd_setup(const setup_sm_t *s);
/* True while the LCD should show the "Connected" screen. */
bool setup_sm_lcd_connected(const setup_sm_t *s, uint32_t now_ms);
/* True while the boot decision is still waiting for Ethernet. */
bool setup_sm_boot_pending(const setup_sm_t *s);

/* ---------------- button debounce ---------------- */
typedef struct {
    bool stable_pressed;
    bool last_raw;
    uint32_t last_change_ms;
    uint32_t pressed_at_ms;
} setup_btn_t;

void setup_btn_init(setup_btn_t *b, bool raw_pressed, uint32_t now_ms);
/* Feed the raw level every poll. Returns true once per completed short click (on release). */
bool setup_btn_feed(setup_btn_t *b, bool raw_pressed, uint32_t now_ms);

/* ---------------- setup join sequence (pure logic) ---------------- */
#define SETUP_JOIN_DISCONNECT_MS 3000u
#define SETUP_JOIN_IDLE_GRACE_MS 600u
#define SETUP_JOIN_TIMEOUT_MS    30000u
#define SETUP_JOIN_RETRY_MS      1000u

typedef enum {
    SJ_IDLE = 0,
    SJ_DISCONNECTING,   /* old connection is being closed */
    SJ_READY,           /* driver can now load the new credentials and connect */
    SJ_CONNECTING,      /* new connection requested */
    SJ_DONE,
    SJ_FAILED
} setup_join_phase_t;

typedef struct {
    setup_join_phase_t phase;
    bool was_associated;   /* the old connection was up: a disconnect event is required */
    bool secured;
    bool associated;       /* associated with the requested SSID */
    bool retry;
    uint8_t auth_failures;
    uint8_t last_reason;
    uint32_t started_ms;
    uint32_t last_fail_ms;
    char ssid[33];
    const char *error;
} setup_join_t;

void setup_join_begin(setup_join_t *j, uint32_t now, const char *ssid, bool secured, bool old_active, bool old_associated);
void setup_join_connect_issued(setup_join_t *j, bool ok);
void setup_join_on_associated(setup_join_t *j, const char *ssid);
/* Returns true if the caller should reconnect immediately using normal auto-reconnect rules.
 * (false whenever the join sequence owns the station.) */
void setup_join_on_disconnected(setup_join_t *j, uint32_t now, uint8_t reason);
void setup_join_on_ip(setup_join_t *j);
/* Advance timers. */
void setup_join_tick(setup_join_t *j, uint32_t now);
bool setup_join_owns_station(const setup_join_t *j);

/* Change only Wi-Fi SSID, password and Wi-Fi IP settings. Returns NULL on success or an error message.
 * dhcp=true stores automatic addressing; static fields are used only when dhcp=false. */
const char *setup_apply_wifi_config(b30_config_t *cfg, const char *ssid, const char *pass, const b30_ip_cfg_t *ip);

/* ---------------- single-QR setup screen steps ---------------- */
#define SETUP_STEP_CLIENTS 8
typedef struct {
    bool step2;
    int leased;
    struct { uint8_t mac[6]; char ip[20]; } clients[SETUP_STEP_CLIENTS];
} setup_steps_t;

void setup_steps_reset(setup_steps_t *s);
/* A phone received a DHCP lease from the setup AP: go to step 2. */
void setup_steps_on_lease(setup_steps_t *s, const uint8_t mac[6], const char *ip);
/* A client left the setup AP. remaining = number of clients still connected. */
void setup_steps_on_disconnect(setup_steps_t *s, const uint8_t mac[6], int remaining);
/* Most recent leased phone IP, or "". */
const char *setup_steps_phone_ip(const setup_steps_t *s);
