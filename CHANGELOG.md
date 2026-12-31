# Changelog

All notable changes to Costean OS for B30 are documented here.
This firmware is experimental and published as source only until verified on real B30 hardware.

## 1.0.0 (first public test build)

- **Safe start:** after flashing, the screen, Ethernet, Wi-Fi setup, web page and API all work, but the hash boards stay unpowered (regulator outputs off, no chip initialization, no chip temperature polling, no AutoTune, no pool work) and the fans run at a fixed 40%. A "Safe start: hashing off" banner on the web dashboard and a safe start screen on the LCD each offer **Start hashing** (LCD: hold 2 seconds to confirm). Start hashing saves the setting, switches to Eco and powers the boards with the normal ramp. Later boots mine normally.
- **Automatic fallback:** more than 2 unexpected restarts (crash, watchdog, brownout) within about 5 minutes after hashing starts returns the next boot to safe start, with the reason shown. Clean reboots and OTA updates do not count. **Return to safe start** is on the web dashboard and in `POST /api/tuning`.
- **Per-chip health:** nonces, shares, estimated hashrate, hardware errors, temperature reads and no-reply counts for each of the six chips. A weak chip is flagged on the Dashboard **Chip Health & Per-Chip Frequency** card, the LCD **Chip health** page and `GET /api/chip_health`.
- **Manual per-chip frequency:** −/+ change one chip by 6.25 MHz through the Chip Tuning per-chip setting and its 60-second trial and confirm, from 300 MHz up to the mode frequency. **Reset all to mode default** restores every chip. Smart AutoTune cannot start while any chip differs from the mode frequency.
- **Chip temperatures:** die temperature readings for all six BM1373 chips, refreshed every second while the board is powered, shown on the web dashboard, Chip Tuning, LCD and `/api/status`. Unavailable readings show `--`. The conversion uses the BM1372-family formula, confirmed on BM1372 hardware; a final cold/hot check on the B30's BM1373 chips is pending.
- **Chip temperature protection:** 95 °C chip limit; chip power shuts down after two consecutive over-limit safety checks. Board (70 °C) and regulator (100 °C) limits remain active. Automatic fan control uses the hottest chip, or the board temperature when no chip reading is available.
- **Graphical touch LCD (LVGL v9):** LVGL v9.6.1 with a single 240 × 24 RGB565 partial DMA buffer in internal RAM (no PSRAM required) and smooth Montserrat fonts. CST816 capacitive touch, eight swipeable pages (Overview with hashrate gauge and 10-minute sparkline, Hash board 0/1 with chip tiles, Mining pool with latency bar, Fans & temps, Network with dashboard QR, Clock, Chip health), swipe-down status bar, tap-to-wake and auto-dim, and Block Found confetti with tap-for-details and 2-second hold-to-dismiss.
- **Auto-rotate:** SC7A20 3-axis accelerometer with orientation hysteresis, plus a manual rotation override on the System tab.
- **RGB strip lighting:** 34-LED addressable RGB strip on GPIO 8 with Solid, Breathing, Rainbow, Status and Block Found modes, quiet hours, standby-off option, 65% brightness cap and a web Lighting card.
- **Wi-Fi setup by QR code:** two-step LCD setup showing one large QR code at a time (join the open setup network `Costean_XXXX`, then open the setup page). Ethernet gets DHCP automatically. A short press of the reset button reopens Wi-Fi setup and never factory resets the miner.
- **Mining and pools:** BM1373 dual-chain mining, four saved pool slots with Stratum V1, Stratum V1 over TLS and Stratum V2 (Noise NX), automatic pool failover and split-pool mode.
- **Chip tuning:** synchronized and independent board tuning, Eco, Normal and Turbo presets, custom profiles, and Smart AutoTune, with a 60-second trial and confirm for every change.
- **Schedules and standby:** weekly schedule windows with **Every day**, **Weekdays**, **Weekends** and **Clear** quick buttons, profile windows and standby.
- **Diagnostics:** detailed logs with an event timeline, Network tab, last-restart reports, Discord alerts and Block Found celebration.
- **Web API:** documented HTTP API ([docs/API.md](docs/API.md)).
- **Defaults:** public-pool.io, blank wallet and zero developer fee.
