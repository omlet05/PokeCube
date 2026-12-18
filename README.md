# Sulpog

Pokémon GO Plus emulator for the **Waveshare ESP32-S3-Touch-LCD-1.54** (fork).

Sulpog is a DIY clone of the classic **Pokémon GO Plus** accessory (not the "GO Plus +"). It uses an ESP32-S3 board's Bluetooth LE to talk to the Pokémon GO app on your phone, and its 1.54" 240x240 touch screen as a full on-device user interface: live statistics, a session clock, battery gauge, and a complete settings menu you can drive entirely with your finger.

This README is a practical mini user guide for the current firmware (branch `port/esp32s3-waveshare-1p54`).

![Waveshare ESP32-S3-LCD-1.54](Waveshare-ESP32-S3-LCD-1.54.jpg "Waveshare ESP32-S3-LCD-1.54")

![Waveshare ESP32-S3-LCD-1.54 details (buttons, LCD, connectors)](Waveshare-ESP32-S3-LCD-1.54-details.jpg "ESP32-S3-LCD-1.54 details")

---

## 1. Your board at a glance

**[Waveshare ESP32-S3-Touch-LCD-1.54](https://www.waveshare.com/esp32-s3-lcd-1.54.htm)** — ESP32-S3R8, 1.54" 240x240 ST7789 LCD (262K colors) with a capacitive **CST816S** touch panel, 2.4GHz Wi-Fi + BLE 5, **case and 3.7V MX1.25 LiPo battery included**. No extra case or battery is needed.

Only three physical buttons are used by the emulator (the circled numbers refer to the details image above); every other numbered part (MCU ①, audio ③④⑯, IMU ⑥, mics ⑪, TF ⑫, Type-C ⑬, battery ⑭, LCD ⑮⑰, speaker…) is not used.

| Marker | Button | GPIO | Role |
|--------|--------|------|------|
| **8** | **PLUS** | **GPIO4** | The GO Plus button in Pokémon GO (spin PokéStop / throw ball). Short press: open Settings. Long press: cycle GUI color. |
| **9** | **PWR** | **GPIO5** | Power / backlight / Back. This is the **middle of the three right-side buttons**. |
| **10** | **BOOT** | **GPIO0** | Hold + reset = bootloader/download mode (flashing only). Otherwise unused. |

The same firmware binary also runs on the plain ESP32-S3-**LCD**-1.54 (no touch panel): the board is probed at boot, and if no touch controller answers, everything works with the physical buttons only.

---

## 2. Quick start

### Prerequisites

- **ESP-IDF v5.x** (tested with **v5.3.2**) installed and its environment loaded.
- A **Pokémon GO Plus key set** extracted with the Suota Go+ app (see [section 10](#10-getting-your-keys-suota-high-level)) and placed in `main/secrets.c`.

### Build & flash

```bash
. ~/esp-idf-v5.3.2/export.sh        # or your ESP-IDF v5 install
idf.py set-target esp32s3           # applies sdkconfig.defaults.esp32s3
idf.py build
# Put the board in bootloader mode: hold BOOT (marker 10, GPIO0),
# press RESET, release BOOT.
# NOTE: the partition table changed (1.5 MB / 0x177000 app) -> erase flash once
# before the first flash:
# idf.py -p /dev/ttyACM0 erase_flash
idf.py -p /dev/ttyACM0 flash monitor
```

### Secrets warning

> **Never commit `main/secrets.c`.** It contains your extracted Pokémon GO Plus device key and blob — treat it like a password. Copy `main/secrets.c.example` to `main/secrets.c` and fill in your own keys; the file is git-ignored. Settings and statistics live in **NVS** flash on the device and survive reboots, but they are per-device and not part of the repo.

---

## 3. The Home screen

The Home screen is the dashboard. Its layout depends on the connection state:

```
+--------------------------------------------------+
| Ready                                    P0      |  status (left) + PGP profile (right)
+--------------------------------------------------+
|  CAUGHT        FLED        STOPS                 |  session statistics
|    12           3            45                  |
|                                                  |
|                     Ready                        |  center state text
|              Tap for settings                    |  hint (Ready state)
|                                                  |
|                                                  |
| 60s                                     [bat] 82%|  sleep countdown (left) + battery (right)
+--------------------------------------------------+
```

- **Top bar**: connection state (`Sulpog` / `Ready` / `Connecting` / `Connected`) on the left, active PGP profile (`P0`…`P5`) on the right.
- **Statistics**: three columns — CAUGHT, FLED (seen but fled), STOPS (spun) — redrawn only when a value changes.
- **Session clock**: while **Connected**, a `MM:SS` session countdown appears in the center under a `SESSION` label (it starts at `60:00` when the connection opens; when it reaches `00:00` the device writes its stats to NVS and restarts). Ready and Connecting never show a stale clock. Each 1 Hz tick rewrites **only the five fixed-width glyph cells** of the digits (background + new pixels in one transaction) — there is no full-screen or central white erase flash.
- **Bottom bar**: on the left, the Ready inactivity sleep countdown (`60s`…), or `USB` while charging; on the right, the battery percentage and icon, with `CHG` while charging or a red `LOW` warning below 3.50 V.

**Tap anywhere on the Home screen to open Settings.**

---

## 4. The Settings list

The Settings menu has **17 rows**, shown **6 at a time** (30 px each) with a page indicator and touch scroll buttons:

```
+--------------------------------------------------+
| SETTINGS                              1-6/17     |
+--------------------------------------------------+
| Backlight                                    3   |
| Max conn                                     1   |
| LED                                          on  |
| Autospin                                     off |
| Autocatch                                    off |
| Log level                                    2   |
|                                                  |
|     [   ^   ]   [   Back   ]   [   v   ]         |
+--------------------------------------------------+
  ^ / v scroll through all 17 rows.
  One tap on a row directly opens its editor or action.
  Back exits to Home. The title and empty space are inert.
```

**One tap on a row directly opens its editor or action** — there is no select-then-confirm-two-taps sequence. Navigation back is via **explicit Back buttons only** (the drawn `Back` rectangles); large invisible touch strips are deliberately not used, because they caused accidental exits.

### The 17 rows, in order

| # | Row | Kind | Values | Default | Notes |
|---|-----|------|--------|---------|-------|
| 1 | **Backlight** | value | 0–3 (0 = screen off) | 3 | Live preview; OK saves, Back restores (see §5) |
| 2 | **Max conn** | value | 1–6 | 1 | Maximum BLE connections |
| 3 | **LED** | value | on / off | on | GO Plus LED |
| 4 | **Autospin** | value | on / off | off | Auto-spin PokéStops |
| 5 | **Autocatch** | value | on / off | off | Auto-catch Pokémon |
| 6 | **Log level** | value | 0–7 | 2 | Verbosity of the serial log |
| 7 | **Advertise** | value | on / off | on | BLE advertising |
| 8 | **PGP profile** | value | 0–5 | 0 | Secrets slot; changing it reboots the device |
| 9 | **GUI color** | value | 9 colors | 0 | Accent color of the UI |
| 10 | **Language** | value | English / Francais | English | Persisted in NVS (see §8) |
| 11 | **Screensaver** | value | off / 10s / 30s / 60s / 2min | 30s | Inactivity screen-off while connected |
| 12 | **Menu timeout** | value | off / 10s / 30s / 60s / 2min | 30s | See below |
| 13 | **Auto lock** | value | on / off | off | Lock on sleep so wake is locked (see §7) |
| 14 | **Lock screen** | action | — | — | Locks immediately; `n/a` without touch panel |
| 15 | **Power off** | action | — | — | Asks for confirmation |
| 16 | **Restart** | action | — | — | Asks for confirmation |
| 17 | **Exit** | action | — | — | Closes the menu, back to Home |

All value rows wrap around at both ends of their range. Settings are **persisted in NVS** and survive reboots and power cycles.

### Menu timeout

**Menu timeout** (default **30 s**, choices **off / 10s / 30s / 60s / 2min**) is a safety net: if the menu is left untouched, the firmware **returns to Home and safely cancels whatever was in progress** — an open editor (a Backlight live preview is reverted to the saved level) or a pending Power off / Restart confirmation. Any touch or button press resets the timer, so active use keeps the menu open indefinitely; setting it to `off` disables the timeout.

---

## 5. Editing a value — the Backlight editor

Tapping a value row opens a dedicated edit screen with large **− / OK / +** buttons and an explicit top-right **Back** button:

```
+--------------------------------------------------+
| EDIT                                      Back   |
+--------------------------------------------------+
|                   Backlight                      |
|                      2                           |
|                 Live preview                     |
|                                                  |
|      [   -   ]   [   OK   ]   [   +   ]          |
|                                                  |
|               PWR long = Back                    |
+--------------------------------------------------+
```

**Backlight is special: it previews live.** Every − / + press (touch or physical button) changes the actual backlight duty immediately so you can see the result, but **nothing is saved yet**:

- **OK** saves the new level to NVS and returns to the list.
- **Back** (or PWR long, or the menu timeout) **restores the previously saved level** — the preview is simply discarded.
- Level **0** (screen off) keeps the **last visible preview** on screen until you press **OK**, so the editor can never disappear before you confirm; OK then really turns the screen off.

Other value rows show the hint `OK = save` and apply only on OK.

---

## 6. Actions and confirmation

**Power off** and **Restart** always ask first:

```
+--------------------------------------------------+
| CONFIRM                                     Back |
+--------------------------------------------------+
|                  Power off?                      |
|               Choose an option                   |
|                                                  |
|          [   NO   ]       [   YES   ]            |
|                                                  |
|               PWR long = Back                    |
+--------------------------------------------------+
```

- **NO**, the top-right **Back** button, or PWR long = cancel, back to the list.
- **YES** = execute (Power off releases the battery latch; Restart reboots).

**Lock screen** and **Exit** act immediately, with no confirmation.

---

## 7. The Lock screen

Select **Settings → Lock screen** to block accidental input (pocket, bag…):

```
+--------------------------------------------------+
|                     SULPOG                       |
|                                                  |
|                  SCREEN LOCKED                   |
|                                                  |
|                 Touch + hold 3 s                 |
|                anywhere to unlock                |
|                                                  |
|             [#############-------------]         |
|                     42%                          |
|                                                  |
|              Release early to cancel             |
+--------------------------------------------------+
```

- **Unlocking requires one continuous 3-second touch anywhere on the screen.** A progress bar and percentage fill while you hold; **releasing early cancels and resets the bar**. A short tap does nothing.
- While locked, normal touch actions and the PLUS/PWR shortcuts are ignored. PWR can only wake the panel; holding it ≥ 4 s still powers off safely. On a lock wake, a **nonzero saved backlight level is preserved**, while a **saved level of 0 wakes at the visible default 3 and persists it** (you cannot wake to an invisible level-0 backlight).
- The lock is **retained in RTC memory across Ready deep sleep**, so it is still active after wake. An intentional **Power off clears it**.
- This is an accidental-input lock, **not an authentication boundary**.
- On a board **without a working touch panel**, the row shows `n/a` and any retained lock is cleared at boot, so the device can never become unusable.

### Auto lock

**Auto lock** (default **off**) automates this: when enabled, the firmware locks the screen **just before any sleep** — both the Screensaver timeout and the Ready inactivity deep sleep — so that **waking the device lands on the lock screen** instead of an unprotected Home screen. Unlock with the same continuous 3 s hold.

---

## 8. Language

**Settings → Language** offers **English / Francais** (default **English**), persisted in **NVS** (`lang`) so it survives reboots.

- The embedded fonts are **ASCII-only**, so French device text intentionally avoids accents (`Luminosite`, `Veille`, `Eteindre`, `Verrouillage`…).
- **Serial logs always remain in English**, whatever the UI language, to keep diagnostics unambiguous.

---

## 9. Navigation flow

```
                              tap anywhere / PLUS short
                    +----------------------------------+
                    |                                  |
                    v                                  |
+---------+   tap a row   +-----------+   tap value row   +----------+
|  HOME   |-------------->| SETTINGS  |------------------>|  EDITOR  |
|         |               | 17 rows   |                   | -  OK  + |
+---------+               +-----------+                   +----------+
     ^                         |  ^                             |
     |                         |  |                             |  OK = save
     |                    Back |  | Exit row                    |  & return
     |                    btn  |  | / menu timeout              |  to list
     |                         |  | (30 s default: cancels      |
     |                         |  |  edit/confirm safely,       |
     |                         |  |  restores preview)          |  Back = cancel
     |                         |  |                             |  (preview restored)
     |                         v  |                             v
     |                    +------------+   NO            +------------+
     |                    |  CONFIRM   |---------------->| SETTINGS   |
     |                    | Power off? |                 | (list)     |
     |                    | Restart?   |   YES           +------------+
     |                    +------------+   |
     |                          |          v
     |                          |     Power off / Restart
     |                          |
     |                 tap "Lock screen" row
     |                          v
     |                    +---------------+   continuous 3 s hold   +---------+
     |                    |  LOCK SCREEN  |------------------------>|  HOME   |
     |                    | [#####---] 42%|      anywhere           +---------+
     |                    +---------------+   (release early=cancel)
     |                          |
     +--------------------------+-------------------------------------------+
           any Back / Exit / menu timeout returns here, safely
```

Physical buttons work in parallel everywhere:

| Input | In the list | While editing | On confirmation |
|---|---|---|---|
| **PLUS short** | next row | value +1 (wraps) | — |
| **PLUS long (≥1.2 s)** | open editor / run action | confirm & save (OK) | YES (confirm) |
| **PWR short** | previous row | value −1 (wraps) | Back (cancel) |
| **PWR long (≥1.2 s)** | exit menu | Back (cancel) | Back (cancel) |
| **PWR ≥ 4 s** | power off (always works) | power off | power off |

---

## 10. Getting your keys (SUOTA, high level)

The firmware needs the device key and blob of a real Pokémon GO Plus, extracted with **Suota Go+**:

- Ready-to-install APK for **Android 17 (API 37)**: [Suota-Go-Plus-Modern releases](https://github.com/omlet05/Suota-Go-Plus-Modern/releases) (source included as the `suota-go-plus-modern` submodule; fork of [Jesus805/Suota-Go-Plus](https://github.com/Jesus805/Suota-Go-Plus), migrated to .NET MAUI).
- Firmware `.img` files and the extracted keys JSON go to `Android/data/com.coderjesus.suota_pgp/files/SuotaPgp/` on the phone.
- If you get an error at step 10, pair the device manually, then it works.
- Copy the extracted keys into `main/secrets.c` (never commit it — see the warning in §2).

These steps use the companion app and the **original** GO Plus firmware only; the Sulpog firmware itself and the SUOTA code are unchanged by this port's UI work.

---

## 11. Sleep, wake, and power

- **Power on (battery)**: press **PWR** once. The firmware latches `BAT_EN` (GPIO2) HIGH at boot, so the board keeps running on the LiPo when USB is unplugged.
- **PWR short press**: cycles the backlight `3 → 2 → 1 → 0 (off)`; pressing while off wakes at level 3. The level is persisted in NVS. Level 0 is a real off state — no invisible touch targets.
- **PWR long (≥ 1.2 s)**: toggles the screen on/off immediately (in the menu it works as **Back**).
- **PWR ≥ 4 s**: powers the board off by releasing the battery latch (on USB the board stays powered).
- **Hold PWR ≥ 2.5 s while powering on**: switch to the next configured **PGP profile** (empty slots are skipped; a short press to power on does *not* switch profile).
- **Ready inactivity deep sleep**: on battery, after **60 s** in the Ready state without input, the board deep-sleeps (the countdown shows in the bottom bar). Any touch or button resets it. **Connecting is sleep-proof** during pairing, and **USB charging keeps the device awake**.
- **Wake**: a short PWR press wakes the board through `ext0` on GPIO5. If wake setup ever fails, the firmware stays awake rather than entering an unrecoverable sleep.
- **Screensaver**: while connected, the screen turns off after the configured inactivity time (default 30 s). While the screen is off, **touch and PLUS are ignored — only PWR wakes it** (a finger held during wake-up is not turned into a phantom tap).
- **Battery safety**: the onboard charger handles CC/CV and 4.2 V termination in hardware. Firmware adds a `LOW` warning below **3.50 V**, and if the cell stays below **3.25 V** while not charging, the board shows `BATT LOW` for 2 s, then cuts the battery latch to protect the cell.

---

## 12. Companion app

This port implements the **control GATT service** of the [pgpemu](https://pgpemu.shrtcts.fr/index.html) project ([shortcuts/pgpemu](https://github.com/shortcuts/pgpemu)), so its Android companion app can connect and manage the device: GET/SET global settings (persisted in NVS), device info, runtime stats, battery, LED state, advertise start/stop, max connections, autospin/autocatch, log level, forget pairings, and restart. The service UUID `bbe87709-5b89-4433-ab7f-8b8eef0d8e40` is advertised in the scan response so the app can find the device. When a setting is changed from the app, a small overlay appears on screen for 5 s (suppressed while the **full menu** or the **lock screen** is open).

---

## 13. Troubleshooting

| Symptom | What to do |
|---|---|
| Board not visible in Bluetooth after a power cycle | It may be on an empty PGP profile. Power on with **PWR held ≥ 2.5 s** until the LCD shows profile 0 (the one with the real keys). |
| Pairing stuck ("pairing in progress" in Pokémon GO) | Forget "Pokemon GO Plus" in the phone's Bluetooth settings (a stale bond blocks re-pairing on Android 16+), then pair again. |
| Screen is off and touch does nothing | That is normal: touch is ignored while the screen is off (including a finger held during wake-up, to prevent phantom actions). Press **PWR** to wake. |
| Locked and a tap does not unlock | Keep **one finger down continuously for 3 s** anywhere; watch the progress bar. Releasing early resets it. |
| Backlight preview "stuck" after leaving the editor | It is not saved: Back, PWR long, or the menu timeout all restore the saved level. Only **OK** saves. |
| Menu keeps closing on its own | That is the **Menu timeout** (default 30 s). Raise it or set it to `off` in Settings. |
| Lock screen row shows `n/a` | The board has no working touch panel (plain LCD-1.54); use the physical buttons. Any retained lock is cleared at boot on such boards. |
| Battery drains fast / device sleeps mid-session | Ready deep sleep after 60 s is by design on battery; use USB charging to stay awake, and note Connecting never sleeps. |
| First flash fails or behaves oddly | The partition table changed (1.5 MB / 0x177000 app): run `idf.py -p <PORT> erase_flash` once, then flash again. |

See [docs/TEST-ESP32S3-LCD-1.54.md](docs/TEST-ESP32S3-LCD-1.54.md) for the hardware test checklist.

---

## 14. Project links

- Go Plus emulator: https://github.com/yohanes/pgpemu
- ESP32 TFT display library: https://github.com/loboris/ESP32_TFT_library
- This fork (original Sulpog): https://github.com/tristannottelman/Sulpog
- Companion app / control service spec: https://github.com/shortcuts/pgpemu
- Key extraction app (Android 17 fork): https://github.com/omlet05/Suota-Go-Plus-Modern

Device-specific pin configuration lives in [components/tft/tftspi.h](components/tft/tftspi.h) (display profile `EXAMPLE_DISPLAY_TYPE == 4`) and [main/pgpemu.h](main/pgpemu.h).

<details>
<summary>Pinout used (Waveshare ESP32-S3-Touch-LCD-1.54)</summary>

| Function | GPIO |
|---|---|
| LCD (ST7789 240x240 SPI) | CS=21, DC=45, RST=40, MOSI=39, SCK=38, backlight=46 |
| Touch (CST816S, I2C, addr 0x15) | SCL=41, SDA=42, RST=47, INT=48 |
| Buttons | PLUS=4, PWR=5, BOOT=0 |
| Battery sense (MX1.25 LiPo, 200K/100K divider x3) | GPIO1 = ADC1_CH0 |
| Battery power latch (BAT_EN) | GPIO2 (held HIGH at boot) |

</details>

---

## Credits & thanks

- **[yohanes](https://github.com/yohanes)** — original [pgpemu](https://github.com/yohanes/pgpemu) ESP32 Pokémon GO Plus emulator.
- **[tristannottelman](https://github.com/tristannottelman)** — [Sulpog](https://github.com/tristannottelman/Sulpog), the fork this project is based on.
- **[loboris](https://github.com/loboris)** — ESP32 TFT display library.
- **[shortcuts/pgpemu](https://github.com/shortcuts/pgpemu)** — companion app / control GATT service spec.
- **[Jesus805](https://github.com/Jesus805)** + **[tinyhack](https://tinyhack.com/2018/11/21/reverse-engineering-pokemon-go-plus/)** — Pokémon GO Plus reverse engineering and [Suota-Go-Plus](https://github.com/Jesus805/Suota-Go-Plus) key-extraction app (see the `suota-go-plus-modern` submodule for the Android 17 fork).
- **[Waveshare](https://www.waveshare.com)** — ESP32-S3-LCD-1.54 board.
- **[omlet05](https://github.com/omlet05)** — ESP32-S3 Waveshare port (this branch `port/esp32s3-waveshare-1p54`): on-screen menus, touch UI, battery management, display profiles.

## AI assistance & testing

This project was developed **with AI assistance (Mistral Vibe)**. The companion app ([Suota Go+ Modern](https://github.com/omlet05/Suota-Go-Plus-Modern)) was tested end-to-end on **two phones** — a **Google Pixel 10 Pro XL (Android 17 beta)** and a **Redmi Note 7 (Android 12)** — and with a **real Pokémon GO Plus**: SUOTA patch, Device Key + Blob extraction (keys now in `main/secrets.c`, git-ignored) and firmware restore were all verified on real hardware.

## License

MIT License

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
