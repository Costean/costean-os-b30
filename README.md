# Costean OS for B30

**Costean OS 1.0.0** is open-source Bitcoin mining firmware for the ESP32-S3 B30 miner, with a built-in web interface, a graphical touch screen and no developer fee. The name *costean* is an old mining word for a trench dug to find a lode. The project is independent and is not affiliated with, or endorsed by, the manufacturer of the B30.

![Costean OS touch screen: overview, hash board, fans and temperatures, and Block Found — example data](docs/images/hero.png)

![Web dashboard — example data](docs/images/web-dashboard.png)

*Screenshots are rendered from the firmware with example data.*

## First startup (safe start)

After flashing, Costean OS starts in **safe start**: the screen, Ethernet, Wi-Fi setup, web page and API all work, but the hash boards stay **unpowered**. The regulators stay off, the chips are not initialized, and no pool work is done. The fans run at a fixed 40%. This is the default on a fresh install and whenever the saved "hashing allowed" setting is missing, for example after flashing over another firmware.

1. **Flash** Costean OS (see [Flashing](#flashing)).
2. **Connect** Ethernet, or [set up Wi-Fi](docs/WIFI_SETUP.md).
3. **Check the screen.** The LCD shows **"Safe start: hashing off"** with the reason and the web address.
4. **Check the network and web page.** Open the address shown on the screen. The dashboard shows the same **"Safe start: hashing off"** banner.
5. **Press Start hashing.** Use the button on the web banner, or hold the **Start hashing** button on the LCD for 2 seconds. Costean OS saves "hashing allowed", switches the tuning to **Eco** and powers the boards up with the normal gradual ramp. Later boots mine normally with your saved settings.

**Automatic fallback.** If the miner restarts unexpectedly (crash, watchdog or power dip/brownout) more than 2 times within about 5 minutes after hashing starts, the next boot returns to safe start and the banner shows the reason. A normal restart, a user reboot or an OTA update does not count. After 5 minutes of stable hashing the counter is cleared, so later unexpected restarts do not trigger the fallback.

**Going back to safe start.** Use **Return to safe start** on the web dashboard (it asks for confirmation), or send `{"action":"safe_start_return"}` to `POST /api/tuning`. The boards are unpowered again until you press Start hashing. Do not hold the BOOT button (GPIO0) at power-on for this: that puts the ESP32-S3 into download mode.

Details: [docs/SAFE_START.md](docs/SAFE_START.md).

![Web dashboard in safe start — example data](docs/images/web-safe-start.png)

<img src="docs/images/lcd-safe-start.png" alt="LCD safe start screen — example data" width="240">


[First startup](#first-startup-safe-start) · [Features](#features) · [Hardware](#hardware) · [Safety](#safety) · [Step 1: Back up](#step-1--back-up-your-miner) · [Build](#build-from-source) · [Flash](#flashing) · [API](#web-api) · [Credits](#credits) · [License](#license)

## Features

| Area | What it does |
|---|---|
| **Mining and pools** | Four saved pool slots using Stratum V1, Stratum V1 over TLS or Stratum V2. Automatic failover, split-pool mode and a live dashboard with hashrate history. [Details](docs/WEB_INTERFACE.md#mining-and-pools) |
| **Chip temperatures** | Reads the die temperature of all six BM1373 chips, shown on the web dashboard, Chip Tuning page and LCD. Missing readings show `--`. [Details](docs/CHIP_TEMPERATURE.md) |
| **Graphical touch LCD** | LVGL v9 touch interface with eight swipeable pages, gauges, a hashrate chart, a swipe-down status bar and auto-rotate. [Details](docs/TOUCH_SCREEN.md) |
| **Wi-Fi setup** | Ethernet connects automatically. Without Ethernet, two QR codes join the miner's setup network and open the Wi-Fi setup page. [Details](docs/WIFI_SETUP.md) |
| **Schedules and standby** | Up to eight weekly windows for standby, a preset or a saved profile, with one-click buttons for every day, weekdays and weekends. [Details](docs/SCHEDULES.md) |
| **Chip health** | Per-chip hashrate, hardware errors and weak-chip flags, with manual frequency for each chip. [Details](docs/PER_CHIP_TUNING.md) |
| **Chip tuning** | Eco, Normal, Turbo and Custom presets; synchronized or independent boards; five saved profiles; 60-second trials; optional Smart AutoTune. [Details](docs/WEB_INTERFACE.md#chip-tuning) |
| **Block Found and Discord** | Celebrates a found block on the screen and in the web interface, and can send optional Discord alerts for blocks and miner problems. [Details](docs/WEB_INTERFACE.md#block-found) |
| **Logs and restart reports** | Filterable event timeline and system logs, with reports explaining the last three restarts. [Details](docs/WEB_INTERFACE.md#logs-and-diagnostics) |
| **Network tools** | DHCP or static IP, Wi-Fi scanning, pool latency graphs and connection tests that don't interrupt mining. [Details](docs/WIFI_SETUP.md#network-tools) |
| **RGB lighting** | Controls the 34-LED addressable strip with color effects, status indication and quiet hours. [Details](docs/TOUCH_SCREEN.md#rgb-lighting) |

The System & OTA page supports firmware updates to the alternate app slot, restart and factory reset. See the [changelog](CHANGELOG.md) for version history.

![Hash board card with chip temperatures — example data](docs/images/web-chips.png)

![Chip health and manual per-chip frequency — example data](docs/images/web-chip-health.png)

<p>
  <img src="docs/images/lcd-chips.png" alt="LCD Chip health page — example data" width="240">
</p>

![Schedule settings with quick day buttons — example data](docs/images/web-schedule.png)

## Hardware

| Part | Hardware |
|---|---|
| Controller | ESP32-S3, 16 MB flash |
| Mining chips | 2 chains × 3 BM1373 (6 chips) |
| Power | 2 × TPS546 regulators (PMBus), one per hash board |
| Board temperature | 2 × TMP75 sensors |
| Fans | EMC2302 dual PWM fan controller |
| Network | W5500 SPI Ethernet and Wi-Fi |
| Display and touch | 1.54-inch, 240 × 240 ST7789 LCD; CST816 capacitive touch |
| Orientation | SC7A20 3-axis accelerometer |
| Lighting | 34-LED addressable RGB strip (GPIO 8) |

## Safety

> [!WARNING]
> **Experimental: not yet tested on real B30 hardware.** This firmware compiles and passes its host tests, but it has not been run on a B30. Flash at your own risk and stay with the miner during the first run.
>
> **Chip temperature readout is newly added.** The conversion was confirmed on BM1372 hardware, and a final cold and hot check on the B30's BM1373 chips is pending.
>
> **For the B30 only:** ESP32-S3, 16 MB flash, two chains of three BM1373 chips. Do not flash it on any other miner.

A safety fault turns off chip power and sets the fans to 100%. Active triggers:

| Condition | Limit |
|---|---|
| Chip temperature | 95 °C or higher on two consecutive safety checks |
| Board temperature | 70 °C or higher |
| Regulator temperature | 100 °C or higher |
| Power per board | Above 300 W |
| Fan stall | Below 600 RPM at 30% fan duty or higher |
| Sensor read failures | 5 consecutive failures |

If chip readings are unavailable, the board and regulator limits continue to protect the miner, and automatic fans use the board temperature.

### Presets

| Preset | Frequency | Board voltage |
|---|---|---|
| Eco | 460 MHz | 3.06 V |
| Normal (default) | 600 MHz | 3.24 V |
| Turbo | 740 MHz | 3.50 V |
| Custom | 300–800 MHz | 2.90–4.20 V |

Voltage changes ramp in steps of 50 mV or less by default (the configurable step limit is 5–100 mV).

### Defaults

| Setting | Default |
|---|---|
| Primary pool | `public-pool.io:21496`, Stratum V1 |
| Wallet | Blank; enter your own Bitcoin wallet address |
| Developer fee | **None (0%)** |
| Backup pool | Blank and disabled |
| Preset | Normal, synchronized boards (Start hashing in safe start switches to Eco) |
| Fans | Automatic, target 55 °C |
| Network | Ethernet and Wi-Fi use DHCP; hostname `costean-b30` |
| Time | `pool.ntp.org`, UTC |
| Discord alerts, schedules, Smart AutoTune | Off |
| Standby fan speed | 20% |

## Step 1 — Back up your miner

**Mandatory before flashing anything:** follow **[Back up your current firmware first](docs/BACKUP_BEFORE_FLASHING.md)** and take a verified full 16 MB backup over USB. This backup is the only way to restore your original firmware together with your settings. Do not flash without it.

## Build from source

Use **ESP-IDF v5.5.3** with support for the ESP32-S3. These steps are for Linux; install the [ESP-IDF prerequisites](https://docs.espressif.com/projects/esp-idf/en/v5.5.3/esp32s3/get-started/linux-macos-setup.html#step-1-install-prerequisites) first.

```bash
git clone -b v5.5.3 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3
. ./export.sh
cd ..

git clone https://github.com/Costean/costean-os-b30.git
cd costean-os-b30
./build-b30.sh
```

The build downloads the components listed in `main/idf_component.yml` (pinned by `dependencies.lock`) and writes to `build-b30/`. It does not flash the miner. The configuration starts from [sdkconfig.defaults](sdkconfig.defaults). The main output is `build-b30/costean-os-b30.bin`. Other commands are passed to `idf.py`, for example `./build-b30.sh menuconfig`.

### Host tests

On Linux, install a C compiler with AddressSanitizer and UndefinedBehaviorSanitizer support (such as GCC or Clang), Python 3, Node.js, OpenSSL (the command-line tool and the development library `libssl-dev`) and pthread. Optional: install `zbar-tools` (`zbarimg`) to decode the QR codes generated by the tests.

```bash
. ../esp-idf/export.sh
./test/run_host.sh
python3 test/test_ui.py
```

The host tests use cJSON from `$IDF_PATH/components/json/cJSON`; set `CJSON_DIR` to use another copy. The LVGL rendering test runs when `LVGL_HOST_LIB` points to a host build of LVGL v9 and `LVGL_HOST_INC` points to a directory containing both `lv_conf.h` and the `lvgl` source directory.

## Flashing

**There is no prebuilt firmware download yet.** Until Costean OS for B30 has been tested on real hardware, this repository contains source code only.

1. Make sure you have completed [Step 1](#step-1--back-up-your-miner).
2. Confirm that the installed partition table matches your build, then follow the **[flash plan](docs/FLASH_PLAN.md)**. A normal install writes the application at `0x10000` and the OTA data at `0xf10000`, preserving the bootloader and settings.
3. Follow [First startup (safe start)](#first-startup-safe-start): connect Ethernet or [set up Wi-Fi](docs/WIFI_SETUP.md), check the screen and web page while the hash boards are still unpowered, enter your wallet on the **Pool & Wallet** tab, then press **Start hashing**.

To go back to your original firmware, [restore the full backup](docs/BACKUP_BEFORE_FLASHING.md#restoring-your-original-firmware). The partition layout is described in the flash plan and in [partitions-b30.csv](partitions-b30.csv).

## Web API

The miner provides a local HTTP API, which its web interface also uses. For example:

```bash
curl http://192.168.1.50/api/status
```

| Area | Main endpoints |
|---|---|
| Monitoring | `/api/status`, `/api/chips`, `/api/history` |
| Settings and tuning | `/api/config`, `/api/tuning`, `/api/schedule`, `/api/standby`, `/api/resume` |
| Network | `/api/net/status`, `/api/net/history`, `/api/wifi/scan`, `/api/pool/test`, `/api/time` |
| Diagnostics | `/api/logs`, `/api/events`, `/api/diag`, `/api/restart` |
| Device and notifications | `/api/lighting`, `/api/display`, `/api/discord`, `/api/block/dismiss`, `/api/ota`, `/api/reboot` |

See [Web API](docs/API.md) for the full list. Keep the miner on a trusted local network.

## Repository layout

| Path | Contents |
|---|---|
| `main/` | Firmware and embedded web interface |
| `components/` | Stratum V2 and bundled third-party libraries |
| `test/` | Host and web UI tests |
| `docs/` | User guides, installation guides and screenshots |

## Credits

- [bitaxeorg/ESP-Miner PR #2162 ("Add Naja Duo 1202 board support")](https://github.com/bitaxeorg/ESP-Miner/pull/2162) by **benjamin-wilson**, for the BM1372/BM1373 die temperature sensor sequence (`0xB2`/`0xB3`).
- [GPTechinno/bm13xx-rs](https://github.com/GPTechinno/bm13xx-rs) by **GPTechinno**, for the temperature conversion reference.
- [LVGL](https://github.com/lvgl/lvgl) — MIT License, for the graphics library.
- [Montserrat](https://github.com/JulietaUla/Montserrat) — SIL Open Font License 1.1, for the display font.
- [qrcodegen](https://www.nayuki.io/page/qr-code-generator-library) by Project Nayuki — MIT License, for QR codes.
- [libsecp256k1](https://github.com/bitcoin-core/secp256k1) — MIT License, for cryptographic signatures.

## License

Costean OS is licensed under **GPL-3.0** ([LICENSE](LICENSE)). Third-party components keep their own licenses; see [Third-party licenses](docs/THIRD_PARTY_LICENSES.md).
