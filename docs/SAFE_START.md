# Safe start

Safe start lets you check a freshly flashed miner before the hash boards are powered.

## Behaviour

| | Safe start (hashing off) | Hashing allowed |
|---|---|---|
| LCD, Ethernet, Wi-Fi setup, web UI, API | Running | Running |
| TPS546 regulator outputs | Disabled | Enabled, ramped as usual |
| ASIC initialization | Not done | Done |
| Chip temperature polling | Off | Every second |
| Smart AutoTune and tuning ramps | Paused | Normal |
| Pool work sent to the chips | None | Normal |
| Fans | Fixed 40% | Normal control |
| Standby schedule resume | Does not power the boards | Normal |

The saved setting is the NVS key `hash_ok` in the `costean_b30` namespace. If the key is missing, hashing is off.

![Web dashboard in safe start — example data](images/web-safe-start.png)

<p>
  <img src="images/lcd-safe-start.png" alt="LCD safe start screen — example data" width="240">
</p>

## Start hashing

- Web dashboard: **Start hashing** on the banner.
- LCD: hold **Start hashing** for 2 seconds. The button fills as you hold it.
- API: `POST /api/tuning` with `{"action":"safe_start_start"}`.

The setting is saved, the tuning is switched to Eco (460 MHz / 3.06 V) and the boards are powered with the normal start-up ramp. You can change the preset afterwards.

## Automatic fallback

The firmware counts unexpected restarts: panic, interrupt watchdog, task watchdog, other watchdog, brownout, power glitch and CPU lock-up. Power-on, software restarts (user reboot, web restart, OTA) and USB/JTAG resets are not counted.

- The count starts when hashing starts and is kept in NVS across restarts.
- After 5 minutes of hashing without an unexpected restart, the count is cleared and counting stops until hashing is started again.
- If the count goes above 2 (that is, on the third unexpected restart inside the window), the next boot sets hashing off and shows "Repeated unexpected restarts after hashing started".

## Return to safe start

- Web dashboard: **Return to safe start** (asks for confirmation).
- API: `POST /api/tuning` with `{"action":"safe_start_return"}`.

The chips are held in reset, both regulator outputs are turned off and the fans go to 40%.

## API

`GET /api/status` includes:

```json
"safe_start": {
  "hashing_allowed": false,
  "active": true,
  "state": "safe_start",
  "reason": "Hashing has not been started yet",
  "fan_pct_when_off": 40
}
```

`state` is `safe_start`, `starting` or `hashing_allowed`. Reasons: "Hashing has not been started yet", "Repeated unexpected restarts after hashing started", "Returned to safe start by user".

## Notes

- Not yet tested on real B30 hardware.
- Holding the BOOT button (GPIO0) at power-on enters the ESP32-S3 download mode, so it is not used by safe start.
