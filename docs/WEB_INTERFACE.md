# Web Interface

## Dashboard

The self-contained web interface shows live, one-hour average and expected hashrate, up to four hours of hashrate history, efficiency, power, voltage, fan speeds, share counts, best difficulty and recent events. Per-chip hashrate is estimated from nonce responses, alongside each chip's hardware error rate.

![Web dashboard — example data](images/web-dashboard.png)

The dashboard also has a **Chip Health & Per-Chip Frequency** card. See [Per-Chip Health](PER_CHIP_TUNING.md).

![Chip health and manual per-chip frequency — example data](images/web-chip-health.png)

Before hashing is started, the dashboard shows a banner that says **Safe start: hashing off**. See [Safe start](SAFE_START.md).

![Web dashboard in safe start — example data](images/web-safe-start.png)

## Mining and pools

- **Four saved pool slots.** Each slot has its own name, host, port, Bitcoin wallet and worker, and password. Switch roles from the web page without reflashing.
- **Three protocols:** Stratum V1, Stratum V1 over TLS (certificate and hostname verification), and Stratum V2 with Noise NX encryption and an authority public key. Skipping TLS verification or connecting to Stratum V2 without an authority key is optional and off by default.
- **Single Pool mode** with automatic failover to a backup pool across any combination of protocols. A lost connection is retried once after 3 seconds; rejected authorization switches immediately. The miner also fails over after 75 seconds without work. While on the backup, it checks the primary every 60 seconds and returns after three consecutive successful checks.
- **Split Pool mode** divides work between two pools in an adjustable ratio (5–95%). If one drops out, its work moves to the backup pool, or to the other split pool if there is no backup.
- If every pool is down, the miner keeps retrying with 5–60 second backoff and can reuse the last job for up to 10 minutes. Losing a pool does not cut power to the chips.

![Pool slots and protocols — example data](images/web-pool.png)

## Chip tuning

- Presets: **Eco**, **Normal**, **Turbo** and **Custom**.
- **Synchronized tuning** (default): Board 0 is the master and Board 1 follows it.
- **Independent tuning:** each board gets its own voltage, and the chips can run at different frequencies, including a separate frequency for each of the six chips. Voltage is set per board because the three chips on a board share one regulator.
- **Five saved profiles**, a configurable boot default, frequency and voltage steppers, and mirroring between boards.
- **60-second trial:** applied changes ramp gradually (up to 25 MHz per frequency step). Choose **Keep these settings** within 60 seconds or the last confirmed settings return automatically. Only confirmed settings are saved.
- **Smart AutoTune** (optional, off by default) adjusts one chip at a time based on hardware errors and temperature headroom. Its results are also a trial until confirmed.

![Chip tuning — example data](images/web-chip-tuning.png)

## Block Found

When a share meets the network difficulty, the miner's screen wakes and shows a celebration, and every web page shows a gold banner. Both stay until dismissed. The lifetime block count is saved across restarts. Dismissing the celebration only clears the notification; it does not change power, voltage, frequency or fans, and it does not wake the miner from standby. A test button (5–120 seconds) shows the celebration without counting a block or sending an alert.

![Block Found banner — example data](images/web-block-found.png)

## Discord alerts

Optional Discord webhook alerts for a found block, a new best difficulty, pool offline, overheating and periodic status, plus a **Send test** button. The saved webhook is shown masked and is never written to the logs. Block alerts are kept even when the alert queue is full.

![Discord alerts — example data](images/web-discord.png)

## Logs and diagnostics

The Logs page shows free memory, uptime, reset counts, settings storage and network status. The event timeline can be filtered by category and holds up to 64 events; the newest 16 survive a restart and 8 survive a power cycle. System logs can be filtered by severity, tag or text, paused, copied and downloaded. Three KB of log from before a software restart or crash is retained, but not across a power cut.

![System logs — example data](images/web-logs.png)

## Last-restart report

The top of the Logs page shows why the miner last restarted: a crash, power loss, watchdog or software restart. Each report includes uptime, temperatures, hashrate, power, pool and up to 20 preceding log lines (1,800 characters). Crashes also include the crash address. The last three reports are kept. A snapshot saved every 10 minutes preserves recent information if power is lost.

![Last-restart report — example data](images/web-last-restart.png)

## System

The System & OTA page supports firmware updates to the alternate app slot, restart and factory reset.

*All screenshots use example data.*

[Back to README](../README.md)
