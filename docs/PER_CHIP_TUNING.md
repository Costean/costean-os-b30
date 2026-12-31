# Per-Chip Health and Manual Per-Chip Frequency

Costean OS includes a **Chip Health & Per-Chip Frequency** card on the web Dashboard, a **Chip health** page on the LCD, and `GET /api/chip_health`. They help find a weak chip, for example one that makes a miner restart often in Eco mode, and let you lower only that chip's frequency.

> This build has not yet been run on B30 hardware.

![Chip health and manual per-chip frequency — example data](images/web-chip-health.png)

<p>
  <img src="images/lcd-chips.png" alt="LCD Chip health page — example data" width="240">
</p>

## How per-chip health works

Each nonce response carries the address of the chip that produced it. The firmware uses that address to count, for each of the six chips:

- **Nonces**: nonce responses from that chip.
- **Shares**: shares sent to the pool from that chip, and, on Stratum V1, how many of them the pool accepted or rejected. Stratum V2 replies do not identify the share, so accepted and rejected counts stay at zero on V2.
- **Estimated hashrate**: the chip's nonce rate multiplied by the chip difficulty (256).
- **Hardware errors**: nonce responses that fail re-verification.
- **No reply**: addressed temperature reads sent to that chip that got no valid answer, out of the reads sent.
- **Frequency** and **temperature**.

## Weak-chip flags

A chip is compared with the other chips on its own board. Hashrate is divided by the chip's frequency first, so a chip you deliberately slowed down is not flagged just for running slower.

A chip is flagged **weak** when any of these is true:

| Reason | Threshold |
|---|---|
| Low hashrate | Below 70% of the average of the other chips on the same board (frequency-normalized) |
| High errors | Hardware error rate over the last minute 2% or more, after at least 50 checked nonces in that minute. Lifetime totals are shown but not used, because they stay high after a chip is fixed. |
| No reply | At least 20% of addressed temperature reads unanswered, after at least 30 reads and at least 5 misses |
| No nonces | The chip sent no nonces while the rest of its board sent at least 60 |

No chip is judged during the first 120 seconds after boot or before its board has sent 60 nonces; the state shows **Collecting data**. A board whose power is off shows **Off**.

Weak chips are highlighted in red on the web card and the LCD page.

## Finding a weak chip

1. Run the mode where the problem happens (for example Eco) for several minutes.
2. Open the Dashboard **Chip Health** card or swipe the LCD to **Chip health**.
3. Look for a highlighted chip with low "vs board", a high error rate, or many no-reply reads.
4. Lower only that chip with the **−** button, 6.25 MHz per press, and watch whether the restarts stop.
5. If lowering one chip does not help, the board voltage may be too low for all three chips.

## Manual per-chip frequency

The − and + buttons change one chip by 6.25 MHz using the existing Chip Tuning per-chip frequency setting. There is no separate offset.

- Limits: never below 300 MHz and never above the mode frequency: Eco 460, Normal 600, Turbo 740 MHz, or in Custom the base frequency setting.
- Each change is a trial. It ramps gradually, at most 25 MHz per step, with a write addressed to that chip only. Choose **Keep these settings** within 60 seconds, otherwise the last confirmed settings return. Only confirmed settings are saved.
- **Reset all to mode default** sets every chip back to the mode frequency, also as a trial.
- The existing Chip Tuning tab still allows any frequency from 300 to 800 MHz.

## Smart AutoTune

While any chip runs at a frequency other than the mode frequency, Smart AutoTune is paused: it cannot be started, and the card explains why. This keeps AutoTune from overwriting a manual per-chip setting. Reset all chips to the mode default to allow AutoTune again.

## Voltage is per board

Each board has three chips and one voltage regulator, so all three chips on a board share one voltage. A weak chip can only be given its own **frequency**, not its own voltage. Raising the board voltage helps all three chips on that board.

## Last restart

The card shows the last restart reason. A watchdog restart adds a note that a chip that stops answering or floods errors can stall mining. A power-dip restart points to the power supply instead. The firmware does not track ASIC timeouts separately from the reset reason.
