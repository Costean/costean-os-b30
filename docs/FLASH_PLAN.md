# Flashing Costean OS for B30

Costean OS for B30 is **experimental and has not been tested on real B30 hardware**. There is no prebuilt firmware download. Build the firmware yourself by following [Build from source](../README.md#build-from-source).

Run these commands from the root of the repository. Connect the B30 over USB-C and replace `<PORT>` with its serial port.

## Step 1 — Back Up Your Current Firmware First (Mandatory)

Follow [Back up your current firmware](BACKUP_BEFORE_FLASHING.md) and verify the full 16 MB backup. Do not continue without it.

## Step 2 — Check the Partition Table

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 verify_flash 0x8000 build-b30/partition_table/partition-table.bin
```

If the partition table does not match, stop and do not continue with the app-only write.

## Step 3 — Write the Application to `ota_0`

This writes only the application and the OTA data that selects `ota_0`. It preserves the existing bootloader, NVS settings and partition table.

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 write_flash \
  0x10000 build-b30/costean-os-b30.bin \
  0xf10000 build-b30/ota_data_initial.bin
```

Verify the written data:

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 verify_flash \
  0x10000 build-b30/costean-os-b30.bin \
  0xf10000 build-b30/ota_data_initial.bin
```

## Step 4 — Check the First Boot (Safe Start)

After flashing, Costean OS boots into **safe start**: the screen, network and web page work, but the hash boards stay unpowered and the fans run at a fixed 40% until you press **Start hashing**. See [SAFE_START.md](SAFE_START.md).

1. [Connect Ethernet or set up Wi-Fi](WIFI_SETUP.md).
2. Check that the LCD shows **"Safe start: hashing off"** and the web address.
3. Open the Costean OS web interface at that address and check that the dashboard shows the same **"Safe start: hashing off"** banner. Check the board temperatures and fan speeds.
4. Enter your Bitcoin wallet address on the **Pool & Wallet** tab.
5. Press **Start hashing** on the web banner, or hold **Start hashing** on the LCD for 2 seconds. The tuning switches to Eco, the lowest preset, and the boards power up with the normal gradual ramp.
6. Stay with the miner during the first run. If it restarts unexpectedly more than 2 times within about 5 minutes after hashing starts, it returns to safe start and shows the reason.

## Restore the Original Firmware

Follow [Restoring your original firmware](BACKUP_BEFORE_FLASHING.md#restoring-your-original-firmware).

## Optional Recovery — Bootloader and Partition Table

Not needed for a normal install. Use this only if the bootloader or partition table was damaged, and only after taking the full backup:

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 write_flash \
  --flash_mode dio --flash_size 16MB --flash_freq 80m \
  0x0 build-b30/bootloader/bootloader.bin \
  0x8000 build-b30/partition_table/partition-table.bin \
  0x10000 build-b30/costean-os-b30.bin \
  0xf10000 build-b30/ota_data_initial.bin
```

## Partition layout

16 MB flash, dual OTA, with offsets compatible with the stock layout. See [partitions-b30.csv](../partitions-b30.csv).

| Name | Offset | Size | Use |
|---|---|---|---|
| Bootloader | `0x0` | | ESP32-S3 bootloader (preserved by a normal install) |
| Partition table | `0x8000` | 4 KB area | Partition table |
| `nvs` | `0x9000` | 24 KB (`0x6000`) | Settings, restart reports |
| `phy_init` | `0xf000` | 4 KB (`0x1000`) | Radio calibration data |
| `ota_0` | `0x10000` | 7 MB (`0x700000`) | First app slot; initial Costean OS install |
| `artwork` | `0x710000` | 1 MB (`0x100000`) | Existing screen artwork; unused by Costean OS |
| `ota_1` | `0x810000` | 7 MB (`0x700000`) | Second app slot |
| `otadata` | `0xf10000` | 8 KB (`0x2000`) | Selects the app slot to boot |

[Back to README](../README.md)
