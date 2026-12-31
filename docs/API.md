# Web API

The miner serves its web interface and API over HTTP on your local network, for example:

```bash
curl http://192.168.1.50/api/status
```

Use the miner only on a trusted local network and do not expose it to the internet. Clients connected to the Wi-Fi setup network can reach only the Wi-Fi setup endpoints. Configuration requests use JSON; OTA uploads a firmware binary. The request formats are implemented in [main/web_server.c](../main/web_server.c) and used by [main/web_ui.html](../main/web_ui.html).

| Method | Endpoint | Purpose |
|---|---|---|
| GET | `/api/status` | Live miner status: hashrate, power, temperatures, fans, pools, standby and safe start |
| GET | `/api/chips` | Per-chip tuning, hashrate, temperatures and errors |
| POST | `/api/tuning` | Apply, confirm or revert tuning changes; per-chip frequency; safe start actions |
| POST | `/api/chips/reset_errors` | Reset chip error counters |
| GET | `/api/history` | Hashrate history |
| GET, POST | `/api/config` | Read or change miner, pool and network settings |
| GET, POST | `/api/pool/test` | GET reads the latest pool test; POST starts a connection test |
| GET | `/api/net/status` | Ethernet and Wi-Fi status |
| GET | `/api/net/history` | Network history |
| GET | `/api/wifi/scan` | Scan for Wi-Fi networks |
| GET, POST | `/api/time` | Read or change NTP and time zone settings |
| GET | `/api/setup/status` | Wi-Fi setup status |
| POST | `/api/setup/start` | Start Wi-Fi setup |
| POST | `/api/setup/stop` | Stop Wi-Fi setup |
| POST | `/api/setup/wifi` | Save Wi-Fi settings from setup |
| GET | `/api/setup/qr` | Wi-Fi setup QR codes |
| GET, POST | `/api/schedule` | Read or change weekly schedules and standby fan speed |
| POST | `/api/standby` | Enter standby |
| POST | `/api/resume` | Resume from standby |
| GET | `/api/logs` | System logs |
| GET | `/api/events` | Event timeline |
| GET | `/api/diag` | Diagnostics |
| GET | `/api/restart` | Last-restart reports |
| POST | `/api/block/dismiss` | Dismiss the Block Found notification |
| POST | `/api/block/test` | Run a Block Found test |
| GET, POST | `/api/discord` | Read masked or change Discord alert settings |
| POST | `/api/discord/test` | Send a test Discord alert |
| GET, POST | `/api/lighting` | Read or change RGB lighting |
| GET, POST | `/api/display` | Read or change display and touch settings |
| POST | `/api/ota` | Upload firmware to the inactive app slot |
| POST | `/api/reboot` | Restart the miner |
| POST | `/api/factory-reset` | Reset the miner to factory settings |

The web pages themselves are served at `/` and `/setup`. For temperature fields, see [Chip Temperatures](CHIP_TEMPERATURE.md#api-fields).

[Back to README](../README.md)

## Per-chip health

`GET /api/chip_health` returns one entry per chip with `state` (`off`, `warmup`, `ok`, `weak`), `reasons`, `hash_ratio` (frequency-normalized hashrate compared with the other chips on the same board), nonce and share counters, hardware errors, addressed temperature reads and no-reply counts, the set, confirmed and running frequency, and temperature. It also reports `mode_freq_mhz`, whether a trial is `pending`, whether a `manual_chip_freq` is set, and `last_restart` with a note for watchdog, crash or power-dip restarts.

Manual per-chip frequency uses the existing `POST /api/tuning` endpoint, so no new write endpoint was added:

- `{"action":"chip_step","board":0,"chip":1,"delta_mhz":-6.25}` moves one chip by that amount. The result is clamped to 300 MHz minimum and to the mode frequency maximum, and applied as a 60-second trial.
- `{"action":"chip_reset"}` sets every chip back to the mode frequency, also as a trial.
- `{"action":"confirm"}` and `{"action":"revert"}` keep or undo the trial, as on the Chip Tuning tab.

`{"action":"autotune_start"}` is refused while any chip differs from the mode frequency. See [Per-Chip Tuning](PER_CHIP_TUNING.md).

## Safe start

`GET /api/status` includes a `safe_start` object:

| Field | Meaning |
|---|---|
| `hashing_allowed` | `true` when hashing is allowed; `false` while safe start is active |
| `active` | `true` while safe start is active (hash boards unpowered) |
| `state` | `safe_start`, `starting` (Start hashing is being carried out) or `hashing_allowed` |
| `reason` | Why hashing is off: `Hashing has not been started yet`, `Repeated unexpected restarts after hashing started`, or `Returned to safe start by user`. Empty when hashing is allowed |
| `fan_pct_when_off` | Fixed fan speed while safe start is active (40) |

Safe start actions use the existing `POST /api/tuning` endpoint:

- `{"action":"safe_start_start"}`: same as pressing **Start hashing**. Saves hashing allowed, switches to Eco and powers the boards with the normal ramp. Returns 409 if hashing is already allowed or a safety shutdown is active.
- `{"action":"safe_start_return"}`: same as **Return to safe start**. Saves hashing off, holds the chips in reset and turns both regulator outputs off. Returns 409 if already in safe start.

While the boards are unpowered, `expected_ths` is 0 in `GET /api/status` and `GET /api/chips`. `efficiency_jth` is 0 when the boards are unpowered or the hashrate is near zero; each board entry in `/api/status` also reports `efficiency_jth`. `hashrate_1h_ths` is `null` until the first reading is recorded. History is kept in memory only and starts empty at boot; nothing is recorded before the first Start hashing. During safe start, every chip in `GET /api/chip_health` has state `off`.

See [Safe start](SAFE_START.md).
