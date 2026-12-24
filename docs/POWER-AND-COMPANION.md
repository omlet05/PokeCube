# PokéCube Power, Companion App & Troubleshooting

## 1. Sleep, wake, and power

- **Power on (battery)**: Press **PWR** once. Firmware latches `BAT_EN` (GPIO2) HIGH at boot so the board stays powered when USB is unplugged.
- **PWR short press**: Cycles backlight (`3 → 2 → 1 → 0 (off)`), or wakes at level `1` when off.
- **PWR long (≥ 1.2 s)**: Toggles screen on/off (or **Back** in menus).
- **PWR ≥ 4 s**: Powers off by releasing the battery latch (on USB the board stays powered).
- **Hold PWR ≥ 2.5 s at boot**: Switches to the next configured **PGP profile** (skips empty slots; short press at boot keeps the current slot).
- **Ready inactivity deep sleep**: On battery, after **60 s** in `Ready` without input, the board enters deep sleep. `Connecting` is sleep-proof, and USB charging keeps the device awake. Press **PWR** (GPIO5, `ext0`) to wake.
- **Screensaver & two-tap-to-wake**: While connected, the LCD turns off after the configured Screensaver timeout (default 30 s). On touch boards, **two short taps** (< 250 ms each, second within 400 ms of first release) wake the panel from Screensaver or manual screen-off (note: touch INT on GPIO48 is not an RTC wake source, so **PWR** is still required after deep sleep).
- **Battery safety**: ETA6098 handles CC/CV and 4.2 V termination; `CHG` follows `CHG_STAT` (GPIO3). `LOW` warns below **3.50 V**; below **3.25 V** while not charging, the board shows `BATT LOW` for 2 s and cuts the battery latch. See [BATTERY.md](BATTERY.md).

---

## 2. Companion app (Control GATT service)

PokéCube implements the **control GATT service** of [pgpemu](https://pgpemu.shrtcts.fr/index.html) ([shortcuts/pgpemu](https://github.com/shortcuts/pgpemu)), advertised in the scan response under UUID `bbe87709-5b89-4433-ab7f-8b8eef0d8e40`:

- Supports up to **4 simultaneous phone profiles**, per-phone autospin/autocatch, session & lifetime counters, known-device rename/forget, event notifications, battery, runtime stats, LED state, advertising control, log level, and restart.
- **Connection counting**: Counts unique physical links across game and Companion GATT profiles (a phone using both on the same `conn_id` counts once).
- **Safety**: `RESET_CLIENT_STATES` returns `BUSY` while a game link is active; `FORGET_PAIRINGS` drains all links after indication confirmation before erasing bonds and restarting.

---

## 3. Troubleshooting

| Symptom | What to do |
|---|---|
| Board not visible in Bluetooth after a power cycle | Check boot log: `profile P<n> (<model>) keys loaded` means active; `MISSING (advertising off)` means **no slot has keys** (`NO KEYS` screen). Add keys to `main/secrets.c` and reboot. |
| Pairing stuck ("pairing in progress" in Pokémon GO) | Forget `"Pokemon GO Plus"` / `"Pokemon GO Plus +"` in the phone's Bluetooth settings (stale bond on Android 16+), then pair again. |
| Screen is off and a single tap does nothing | Normal: use **two short taps** on touch boards, or press **PWR**. From **Ready deep sleep** only **PWR** works. |
| Locked and a tap does not unlock | Hold **one finger continuously for 2 s** anywhere until the progress bar reaches 100%. |
| Backlight preview "stuck" after leaving editor | Back, PWR long, and Menu timeout revert the preview; only **OK** (touch, PLUS long, or BOOT short in editor) saves it. |
| Menu keeps closing on its own | **Menu timeout** (default 30 s) — raise it or set `off` in Settings. |
| Lock screen row shows `n/a` | Plain LCD-1.54 without touch panel; use physical buttons. |
| `CHG` missing or 100% never appears | Check `BATTERY:` logs (`chg_stat`, `chg`, `power`, `source`). See [BATTERY.md](BATTERY.md). |
| First flash fails or behaves oddly | Partition table is 1.5 MB (`0x177000` app): run `idf.py -p <PORT> erase_flash` once, then flash again. |
