# Back Up Your Current Firmware Before Installing Costean OS

Before writing anything, make a complete copy of the miner's 16 MB flash chip. This copy contains the firmware the miner shipped with or is currently running, its saved settings, the screen artwork and the bootloader. Writing it back later returns the miner to exactly how it was, settings included. Nothing else can do that: a public firmware update file restores the firmware but not your settings.

**What you need**
- A USB-C data cable (some cables only charge) and a computer.
- Python 3 and esptool: `pip install esptool`.
- The miner's serial port: `COM3` or similar on Windows (Device Manager → Ports), `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem…` on macOS. Replace `<PORT>` below with it.

If esptool can't connect, put the board in download mode: hold its BOOT button while plugging in the USB cable (or while pressing reset), then try again.

**1. Read the whole chip** (takes about 5–7 minutes):

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 read_flash 0x0 0x1000000 b30-original-backup-16mb.bin
```

**2. Check the file is complete** — it must be exactly 16,777,216 bytes:

```bash
python3 -c "from pathlib import Path; p=Path('b30-original-backup-16mb.bin'); assert p.stat().st_size == 16777216, 'Incomplete backup'; print('Backup size OK:', p.stat().st_size, 'bytes')"
```

**3. Compare the file against the chip, byte by byte:**

```bash
esptool.py --chip esp32s3 --port <PORT> --baud 460800 verify_flash 0x0 b30-original-backup-16mb.bin
```

**4. Save a checksum** and keep the backup in two places (for example your computer and a USB stick or cloud drive):

```bash
sha256sum b30-original-backup-16mb.bin > b30-original-backup-16mb.bin.sha256
```

On Windows without `sha256sum`, use `certutil -hashfile b30-original-backup-16mb.bin SHA256` and save the output.

Stop here if any step fails. Do not flash without a verified backup.

**Keep the backup private.** It contains your Wi-Fi password, pool and wallet settings and the unit's serial number. Don't post or share it, and don't use someone else's backup on your miner.

**Check that your unit isn't locked.** Open the backup in any hex viewer, or run `strings b30-original-backup-16mb.bin | head -50`. You should see readable text such as `esp32s3` and firmware names. If the file looks like random noise with no readable text, your unit's flash may be encrypted or locked: do not continue.

If you already have an original backup from an earlier Costean OS install, keep that one and give any new backup a different filename. Never overwrite your first backup.

## Restoring your original firmware

```bash
sha256sum -c b30-original-backup-16mb.bin.sha256
esptool.py --chip esp32s3 --port <PORT> --baud 460800 write_flash 0x0 b30-original-backup-16mb.bin
esptool.py --chip esp32s3 --port <PORT> --baud 460800 verify_flash 0x0 b30-original-backup-16mb.bin
```

Power-cycle the miner after the restore completes.
