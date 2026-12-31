# Chip Temperatures

The web dashboard, Chip Tuning page, LCD hash board pages and web API show the die temperature of each of the six BM1373 chips.

> [!NOTE]
> This readout is newly added. The conversion was confirmed on BM1372 hardware. A final cold and hot check on the B30's BM1373 chips is still pending.

## Reading the sensors

Once per second, while a hash board is powered and active, the firmware polls each chip at its individual address (not by broadcast). Before every reading it sends four writes to register `0xB2`, in this order:

1. `0x40020000`
2. `0x60020000`
3. `0x61020000`
4. `0x70020000`

Each write stage is sent to all active chips, followed by a 10 ms wait, so there are four waits of 10 ms per polling cycle. The firmware then reads register `0xB3`. Polling stops while a board's power is off.

## Decoding a reply

A reply is accepted only if bit 31 is set (measurement complete) and bit 30 is clear (no error). The low 16 bits are the count:

```text
°C = count × 683.254 ÷ 4096 − 289.18
```

For example, `0x8000075C` contains the count `0x75C` (1884), which is about 25.1 °C. Values outside −20 °C to 150 °C are rejected. The displayed temperature is the median of the last three good readings.

## Protection and missing readings

- Safety checks and automatic fan control use the hottest latest valid chip reading.
- If a chip is at **95 °C or higher on two consecutive safety checks**, the firmware turns off chip power and sets the fans to 100%.
- A reading older than 5 seconds is discarded. Unavailable chips show `--` on the screen and in the web interface, and `null` in the API.
- If a board has no valid chip temperature, its fans use that board's temperature sensor. The board limit (**70 °C**) and regulator limit (**100 °C**) remain active at all times.

![Hash board card with chip temperatures — example data](images/web-chips.png)

## API fields

| Endpoint | Fields |
|---|---|
| `/api/status` | `chains[].chip_temps`, `chip_temp_valid`, `chip_temps_valid`, `max_chip_temp_c`, `max_chip_temp_latest_c`; also `chip_stats[].temp_c` and `temp_valid` |
| `/api/status` | `home_assistant.board0_chip0_temp_c` through `board1_chip2_temp_c`, `home_assistant.max_chip_temp_c`, `chip_temp_limit_c` |
| `/api/chips` | Per-chip `temp_c` and `temp_valid`, plus board and summary temperature values |

## References

- [ESP-Miner PR #2162](https://github.com/bitaxeorg/ESP-Miner/pull/2162) by benjamin-wilson: sensor sequence.
- [GPTechinno/bm13xx-rs](https://github.com/GPTechinno/bm13xx-rs): temperature conversion.

[Back to README](../README.md)
