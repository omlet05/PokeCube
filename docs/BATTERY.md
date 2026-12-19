# Battery charging and gauge

## Hardware facts

The Waveshare ESP32-S3-LCD-1.54 / Touch-LCD-1.54 uses an **ETA6098** switching Li-ion charger. Firmware does not configure its charge current or termination voltage.

| Signal | Board connection | Firmware use |
|---|---|---|
| `BAT_ADC` | GPIO1 / ADC1_CH0, 200K/100K divider, so `VBAT = ADC × 3` | Battery-voltage estimate |
| `BAT_EN` | GPIO2 | Battery power latch |
| `CHG_STAT` | GPIO3, connected to ETA6098 `STAT` pin 9 | Real charge-status indication |

ETA6098 `STAT` is **open-drain**: it is pulled **low while charging** and becomes **high-impedance when charging is complete**. PokéCube configures GPIO3 as an input with the ESP32 internal pull-up, matching the official Waveshare BSP. A high level therefore means “not actively charging”; it does not, by itself, distinguish a full battery on USB from an unplugged battery.

## What the screen means

- **`CHG` and the lightning bolt** use only the real `CHG_STAT` signal (or the documented fallback if GPIO3 initialization fails). They no longer depend on the battery being above 4.15 V, so they can appear throughout a normal 3.7–4.1 V charge cycle.
- **100%** is a voltage-gauge threshold, not proof of end-of-charge. The gauge uses the official Waveshare BSP's stepped voltage estimate (with an explicit 0% empty guard at/below 3.00 V), not a linear scale or a coulomb counter. The table applies whenever a level update is accepted; the 100 mV hysteresis below can temporarily hold the previous step:

| Measured pack voltage at an accepted update | Display/BLE level |
|---|---:|
| `<= 3.00 V` | 0% (firmware empty guard) |
| `> 3.00 V and < 3.52 V` | 1% |
| `>= 3.52 V and < 3.64 V` | 20% |
| `>= 3.64 V and < 3.76 V` | 40% |
| `>= 3.76 V and < 3.88 V` | 60% |
| `>= 3.88 V and < 4.00 V` | 80% |
| `>= 4.00 V` | 100% |

The bar graph uses this same stepped percentage, so the screen and BLE Battery Level remain consistent. Following the BSP's update behavior, the level is reevaluated only after a **100 mV change from the last accepted sample**. Small fluctuations around a step boundary are therefore held instead of flipping the percentage, gauge, BLE value, and redraw every five seconds. This hysteresis applies only to the percentage; the real `CHG_STAT` indication is not delayed by it.
- The ETA6098 still performs its hardware **4.2 V CC/CV termination**. Consequently, the screen can legitimately show **100% while `CHG` is still present**: the gauge has reached its full-scale threshold but the charger has not terminated yet.
- When the ETA6098 terminates charging, `STAT` becomes high-impedance, GPIO3 reads high through the pull-up, and **`CHG`/the bolt turns off**. The percentage can remain at 100%.
- **Power management** keeps the previous high-voltage heuristic and adds the real signal: actual charging OR `VBAT >= 4.15 V` inhibits Ready sleep/screensaver and preserves the existing USB/countdown behavior. Thus real charging at 3.8 V also keeps the device awake, without removing the old heuristic.

If GPIO3 cannot be initialized, the firmware logs the error and uses the legacy 4.15 V heuristic explicitly until reboot; the log field `source=voltage-fallback` makes this visible instead of silently claiming hardware charge detection. The first battery sample runs in `app_main` before UI/control tasks start, publishing a successful initialization before concurrent readers.

## Diagnostic logs

The firmware logs the first sample, actual charge-state transitions, combined-power transitions, and the first transition to full scale. The format is:

```text
BATTERY: raw=<adc> pin=<mV> vbat=<mV> percent=<0..100> chg=<0|1> power=<0|1> chg_stat=<0|1|-1> source=CHG_STAT
```

- `chg=1`: ETA6098 reports active charging; this drives `CHG`/the bolt.
- `power=1`: actual charging or the preserved high-voltage heuristic; this drives power/sleep policy.
- `chg_stat=0`: GPIO3 is low (active charging).
- `chg_stat=1`: GPIO3 is high (not actively charging / high-impedance at end-of-charge).
- `source=voltage-fallback`: GPIO3 is unavailable and the legacy heuristic is being used.

These logs contain voltage and status only, never PGP keys or MAC addresses.

## Hardware verification checklist

1. Start with a partially discharged battery and connect USB. Confirm `source=CHG_STAT`, `chg_stat=0`, `chg=1`, `power=1`; `CHG` and the bolt must be visible, and Ready deep sleep must be inhibited even below 4.15 V.
2. Continue charging. Once a level update is accepted at or above 4.00 V, the gauge shows 100% while `chg=1` can remain set; this is expected and is not proof of termination. The 100 mV hysteresis can hold the previous step briefly before that update.
3. At ETA6098 end-of-charge, confirm `chg_stat=1`, `chg=0`, and that `CHG`/the bolt disappears. The gauge can remain at 100%.
4. Unplug USB and confirm that active-charge indication clears. The percentage remains only a voltage estimate.
5. To verify that the battery is *physically* charging, measure pack voltage over time or use a known-good USB power meter. Firmware has no charge-current sensor and cannot prove current flow from `STAT` alone.
6. Near each percentage boundary (3.52/3.64/3.76/3.88/4.00 V), verify that ±3 mV noise does not flap the level; a new step is accepted only after the 100 mV update threshold from the last accepted sample.
7. If `source=voltage-fallback` appears, inspect the GPIO3 initialization error. If `chg_stat=0` persists but pack voltage never rises, stop and check the USB supply, cable, battery connector, cell, and charger hardware rather than repeatedly flashing.

## Official references

- Waveshare board documentation and pinout: https://docs.waveshare.com/ESP32-S3-Touch-LCD-1.54
- Waveshare schematic: https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-1.54/ESP32-S3-LCD-1.54-Schematic.pdf
- ETA6098 datasheet (STAT behavior and 4.2 V termination): https://www.eta-semi.com/wp-content/uploads/2022/03/ETA6098_V1.1.pdf
- Official Waveshare examples/BSP (GPIO3 pull-up, active-low STAT, 4.0 V full-scale level): https://github.com/waveshareteam/ESP32-S3-Touch-LCD-1.54
