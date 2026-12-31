# Schedules and Standby

Create up to **8 weekly windows** under Presets & Tuning. Each window runs on selected days and either puts the miner in standby or switches to Eco, Normal, Turbo, Custom or a saved Chip Tuning profile. Overnight windows and daylight-saving changes are supported. When a window ends, the miner returns to your normal tuning.

Entering standby stops work, lowers clocks and voltage, turns off the power stages and runs the fans at 100% to cool down (up to 90 seconds). The fans then drop to the standby speed, **20% by default** (adjustable from 15% to 100%). Temperature safety checks continue during standby.

- If the miner restarts or loses power during a standby window, it stays off.
- **Resume** during a standby window starts mining until that window ends.
- Standby started manually from the dashboard is not ended by the schedule.
- Schedules do nothing until the clock has synced. Standby wins over an overlapping profile window, and a fault always takes priority.
- Block Found and standby are independent: both banners appear together, and the Block Found screen takes over the dim standby display until dismissed.

## Choosing days

Each schedule window has four quick buttons beside **Days**:

| Button | Selects |
|---|---|
| **Every day** | Sunday through Saturday |
| **Weekdays** | Monday through Friday |
| **Weekends** | Saturday and Sunday |
| **Clear** | No days |

The matching button is highlighted. After using one, you can still select or deselect individual days. An overnight window belongs to the day on which it starts: for example, 23:00 to 07:00 on Monday ends on Tuesday morning. An enabled window needs at least one day before the schedule can be saved. Choose **Save schedule** to apply your changes.

![Schedule and standby with quick day buttons — example data](images/web-schedule.png)

[Back to README](../README.md)
