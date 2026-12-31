# Touch Screen

The 240 × 240 color LCD runs a graphical touch interface built on **LVGL v9** with smooth Montserrat typography, round gauges, a 10-minute hashrate sparkline, color-coded temperature tiles and vector icons.

- **Swipe left and right through 8 pages:** Overview (hashrate gauge, power, efficiency, sparkline), Hash board 0, Hash board 1, Mining pool & latency, Fans & temperatures, Network (IP and scannable dashboard QR), a large Clock, and Chip health.
- **Tap to wake** when dimmed, with a configurable auto-dim timeout (default 60 s).
- **Swipe down for the status bar:** shows time, Ethernet/Wi-Fi state, pool status, standby state and a large **Lights** on/off button.
- **Block Found on touch:** gold confetti animation with a tap-for-details view and a **2-second hold ring** to dismiss so accidental bumps never clear it. Dismissing never changes power, clocks or fans.
- **Auto-rotate** via the SC7A20 accelerometer with hysteresis, plus a manual rotation override on the System tab.
- **Chip temperatures:** both hash board pages show each chip's die temperature. If a reading is unavailable or stale, the chip shows `--`.

## Pages

<p>
  <img src="images/lcd-overview.png" alt="Overview" width="180">
  <img src="images/lcd-board0.png" alt="Hash board 0" width="180">
  <img src="images/lcd-board1.png" alt="Hash board 1" width="180">
  <img src="images/lcd-pool.png" alt="Mining pool" width="180">
</p>

<p>
  <img src="images/lcd-fans.png" alt="Fans and temperatures" width="180">
  <img src="images/lcd-network.png" alt="Network dashboard QR" width="180">
  <img src="images/lcd-clock.png" alt="Clock" width="180">
  <img src="images/lcd-statusbar.png" alt="Swipe-down status bar" width="180">
</p>

<p>
  <img src="images/lcd-chips.png" alt="Chip health — example data" width="180">
</p>

The **Chip health** page shows each chip's hashrate, its hashrate relative to the other chips on its board, its frequency, and whether that frequency is the default or set manually. Weak chips are highlighted. See [Per-Chip Health](PER_CHIP_TUNING.md).

## Safe start

Before you press Start hashing, the LCD shows the safe start screen. The hash boards are unpowered. Hold **Start hashing** for 2 seconds to start. See [Safe start](SAFE_START.md).

<p>
  <img src="images/lcd-safe-start.png" alt="Safe start: hashing off — example data" width="180">
</p>

## Block Found and standby

Tap the Block Found celebration to see its details. Hold for 2 seconds to dismiss it. You can also dismiss it from the web interface.

<p>
  <img src="images/lcd-block-details.png" alt="Block Found details" width="180">
  <img src="images/lcd-block-hold.png" alt="Block Found hold-to-dismiss" width="180">
  <img src="images/lcd-standby.png" alt="Standby" width="180">
</p>

*All screens are rendered from the firmware UI with example data.*

## Display settings

Brightness, auto-dim timeout and screen rotation are set in the **Display & Touch** card on the **System & OTA** page.

## RGB lighting

Drives the B30's 34-LED addressable RGB strip on GPIO 8 with a **65% brightness cap** to limit current draw.

- **Effects:** Solid, Breathing and Rainbow.
- **Status mode:** green while hashing, amber in standby, red on overheat or fault, and a blink when the pool connection drops.
- **Block Found:** celebratory light animation until dismissed.
- **Night & standby:** option to turn the strip off automatically in standby and during configurable quiet hours.
- **Controls:** Lighting card with color picker on the System tab, plus a quick Lights on/off button in the LCD swipe-down status bar.

[Back to README](../README.md)
