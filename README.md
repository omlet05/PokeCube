# Sulpog
Pokémon GO Plus emulator using ESP32 with display (fork).

This project is a DIY clone of the classic **Pokémon GO Plus** accessory (not the "GO Plus +"), designed to interact with the Pokémon GO app. It uses an ESP32 board as its core, leveraging its Bluetooth capabilities to communicate with the mobile game.

![Waveshare ESP32-S3-LCD-1.54](Waveshare-ESP32-S3-LCD-1.54.jpg "Waveshare ESP32-S3-LCD-1.54")

![Waveshare ESP32-S3-LCD-1.54 details (buttons, LCD, connectors)](Waveshare-ESP32-S3-LCD-1.54-details.jpg "ESP32-S3-LCD-1.54 details")

### Board layout — buttons used by the emulator (circled numbers on the image above)

Only the three buttons are used; the other numbered parts (MCU ①, audio ③④⑯, IMU ⑥, mics ⑪, TF ⑫, Type-C ⑬, battery ⑭, LCD ⑮⑰, speaker…) are not used by the emulator.

| № | Button | GPIO | Action in this firmware |
|---|--------|------|--------------------------|
| **8** | **PLUS** | **GPIO4** | In Pokémon GO: the GO Plus button (spin PokéStop / throw ball). **Short press: open the on-screen settings menu**; long press: cycle GUI color |
| **9** | **PWR** | **GPIO5** | Short press: cycle LCD backlight `3→2→1→0 (off)→screen off`, then back on; long press ≥1.2 s: screen on/off; ≥4 s: power off (battery latch); **hold ≥2.5 s while powering on: switch to the next configured PGP profile** (empty slots are skipped — a short press to power on does NOT switch profile) |
| **10** | **BOOT** | **GPIO0** | Hold + reset = bootloader/download mode (flashing); otherwise unused |

## Features
This fork adds some features:

* Fully working GUI
* Statistics on screen: caught, spins and flees
* Displays timer
* Displays battery capacity
* 60 seconds to connect
* Stays on while charging
* Setting: turn on/off display
* Setting: change GUI color
* Setting: toggle between multiple PGP secrets (hold the 'display on/off' button and press the power button)

## Requirements

### Board
The heart of the project, providing Bluetooth connectivity, processing power, and GPIO pins for interfacing with the other components.

**[Waveshare ESP32-S3-LCD-1.54](https://www.waveshare.com/esp32-s3-lcd-1.54.htm)** (branch `port/esp32s3-waveshare-1p54`) — ESP32-S3R8, 1.54" 240x240 ST7789 LCD (262K colors), dual microphones, 2.4GHz Wi-Fi + BLE 5, **case and 3.7V MX1.25 LiPo battery included**.

Original board (other branches): [LilyGO TTGO T-Display](https://aliexpress.com/item/33048962331.html) — for that board you also need a 3D printed case and a separate battery.

No extra case or battery is needed for the Waveshare board: the enclosure and the 3.7V lithium battery (MX1.25 connector) are provided with it.

## Get started
Use Suota Go+ to extract the keys from an original Pokémon GO Plus:
- Ready-to-install APK for **Android 17 (API 37)**: [Suota-Go-Plus-Modern releases](https://github.com/omlet05/Suota-Go-Plus-Modern/releases) (source included as the `suota-go-plus-modern` submodule of this repo; fork of [Jesus805/Suota-Go-Plus](https://github.com/Jesus805/Suota-Go-Plus), migrated to .NET MAUI).
- Firmware `.img` files and the extracted keys JSON go to `Android/data/com.coderjesus.suota_pgp/files/SuotaPgp/` on the phone.
- If you get an error at step 10, pair the device manually, then it works.

Add the keys in `main/secrets.c` (copy `main/secrets.c.example` first — it is git-ignored, never commit your keys).

### ESP-IDF version
- Branch `port/esp32s3-waveshare-1p54` (Waveshare ESP32-S3-LCD-1.54): **ESP-IDF v5.x** (tested with v5.3.2).
- Original branches (TTGO T-Display): ESP-IDF v4.3 as documented above.

### Build & flash (ESP32-S3 port)
```bash
. ~/esp-idf-v5.3.2/export.sh        # or your ESP-IDF v5 install
idf.py set-target esp32s3          # applies sdkconfig.defaults.esp32s3 (display type 4, 16MB flash, 8MB PSRAM)
idf.py build
# put the board in bootloader mode: hold BOOT (GPIO0), press RESET, release BOOT
# NOTE: the partition table changed (3MB app) -> erase flash once before the first flash:
# idf.py -p /dev/ttyACM0 erase_flash
idf.py -p /dev/ttyACM0 flash monitor
```

Device-specific pin configuration lives in [components/tft/tftspi.h](components/tft/tftspi.h) (profile `EXAMPLE_DISPLAY_TYPE == 4`) and [main/pgpemu.h](main/pgpemu.h).

### Waveshare ESP32-S3-LCD-1.54 pinout used
| Function | GPIO |
|---|---|
| LCD (ST7789 240x240 SPI) | CS=21, DC=45, RST=40, MOSI=39, SCK=38, backlight=46 |
| Buttons | PLUS=4 (short press: **on-screen menu**, long press: GUI color), PWR=5 (see below), BOOT=0 (bootloader) |
| Battery sense (MX1.25 LiPo, 200K/100K divider x3) | GPIO1 = ADC1_CH0 |
| Battery power latch (BAT_EN) | GPIO2 (driven HIGH at boot to keep the board powered from the LiPo) |

### Buttons and power (Waveshare board)
- **PWR short press**: cycles the LCD backlight level `3 -> 2 -> 1 -> 0 (backlight off, screen still on) -> screen off`; pressing again while off turns the screen back on at level 3. The level is persisted in NVS.
- **PWR long press (>= 1.2 s)**: toggles the screen on/off immediately (backlight follows).
- **PWR very long press (>= 4 s)**: powers the board off by releasing the battery latch (only effective on battery; on USB the board stays powered).
- **Hold PWR at boot** + reset: switches the PGP profile (secrets slot).
- **PLUS short press**: opens the **full-screen settings menu** on the LCD (see below). The small settings overlay still appears automatically for 5 s whenever a setting is changed from the companion app.
- **PLUS long press**: cycles the GUI color.

#### On-screen settings menu (PLUS short press)
Navigable with the two buttons:

| Input | In the menu list | While editing a value |
|---|---|---|
| **PLUS short** | next row | value +1 (wraps) |
| **PLUS long (≥1.2 s)** | enter edit / execute action row | confirm & save |
| **PWR short** | previous row | value −1 (wraps) |
| **PWR long (≥1.2 s)** | exit menu | cancel edit |
| **PWR ≥4 s** | power off (always works) | power off |

Rows: Backlight (0–3, 0 = backlight off but screen on), Max conn (1–6), LED on/off, Autospin on/off, Autocatch on/off, Log level (0–7), Advertise on/off, PGP profile (0–5, applied after reboot), GUI color, Screensaver (off/10s/30s/60s/2min), Power off, Restart, Exit. All values are persisted in NVS. While the menu is open, no other UI (overlay, stats, battery warning, connect events) draws over it.
- **Battery operation**: press PWR once to power on from the LiPo (the button only closes the power P-FET momentarily; the firmware then latches it via GPIO2/BAT_EN). Unplugging USB no longer powers the board off. Charging happens automatically while USB is connected (battery voltage read on GPIO1, "CHG" shown above 4.15V).

### Main changes of the ESP32-S3 port
- ESP-IDF v5 build (CMake `idf_component_register`), target `esp32s3` via `sdkconfig.defaults.esp32s3`.
- SPI: the legacy "lobo" driver (direct register access, incompatible with S3) is replaced by the standard ESP-IDF `spi_master` driver (chunked DMA transfers) in `components/tft/tftspi.c`.
- New display profile `EXAMPLE_DISPLAY_TYPE4` (240x240, row offset 80) in `components/tft/tftspi.h`.
- Bluetooth: Bluedroid (`CONFIG_BT_BLUEDROID_ENABLED=y`) with BLE 4.2 features enabled; pairing fixed for Android 15+ (accept security requests, drop stale bonds, only request encryption when not bonded).
- Battery read on GPIO1 via the `esp_adc` oneshot API + curve-fitting calibration; converted to real battery mV through the onboard x3 divider, LiPo curve 3.0-4.2V, charging detected above 4.15V.
- **Battery safety**: the onboard charger chip handles CC/CV charging, trickle pre-charge for deeply discharged cells and 4.2V termination in hardware. Firmware adds deep-discharge protection: "LOW" warning below 3.50V (on the battery icon and in the settings overlay), and if the cell stays below 3.25V while not charging, the board shows "BATT LOW" for 2s then cuts the battery power latch (GPIO2) so the load stops before the cell is damaged (swelling risk).
- LCD backlight (GPIO46) is driven by LEDC PWM with 4 levels (3=100%, 2=65%, 1=30%, 0=off with the panel still on), persisted in NVS, and always off when the screen is off (PWR button / screensaver / deep sleep).
- Battery power latch: GPIO2 (BAT_EN) is held HIGH from `app_main` (with `gpio_hold_en` for deep sleep), so the board keeps running on the LiPo when USB is unplugged; PWR held >= 4 s cuts the latch to power off.
- **PGP profile at boot**: the profile (`device` in NVS) is only changed when PWR is held **>= 2.5 s while powering on**; a short press (the normal way to power on from battery) keeps the current profile. Empty slots (all-zero MAC) are skipped when cycling. If the board is suddenly not visible in Bluetooth after a power cycle, power it on with PWR held >= 2.5 s until the LCD shows profile 0 (the one with the real keys).
- **Companion app support**: a control GATT service (`bbe87709-5b89-4433-ab7f-8b8eef0d8e40`, command `...41` write / response `...42` indicate / event `...43` notify) compatible with the [shortcuts/pgpemu companion app](https://github.com/shortcuts/pgpemu). Supported ops: HELP, GET_DEVICE_INFO, GET_GLOBAL_SETTINGS, GET_RUNTIME_STATS (uptime/battery/charging), GET_LED_STATE, ADVERTISE_START/STOP, RESTART. The control service UUID is advertised in the scan response so the app can find the device.
- The existing GUI adapts automatically to 240x240 (it uses `_width`/`_height`).

### Companion app compatibility (pgpemu)
This port implements the **control GATT service** of the [pgpemu](https://pgpemu.shrtcts.fr/index.html) project ([shortcuts/pgpemu](https://github.com/shortcuts/pgpemu) on GitHub), so its Android companion app can connect and manage the device:

- Service `bbe87709-5b89-4433-ab7f-8b8eef0d8e40` (advertised in the scan response so the app's scan filter finds it)
- Command char `...41` (write, request = `[opcode][payload]`), response char `...42` (indicate, `[status][opcode][payload]`), event char `...43` (notify, `[seq][type][slot]`)
- Supported: HELP, GET/SET global settings (persisted in NVS), GET_DEVICE_INFO, GET_RUNTIME_STATS / GET_TASK_LIST / GET_CLIENT_STATES (UTF-8 text reports), GET_CLIENT_SUMMARY, GET_BATTERY, GET_LED_STATE, ADVERTISE_START/STOP, SET_MAX_CONNECTIONS, autospin/autocatch toggles, SET_CATCH_MODE, SET_LOG_LEVEL, FORGET_PAIRINGS, RESTART. OTA/provisioning return proper error codes.

### Touch screen menu (ESP32-S3-**Touch**-LCD-1.54 only)
On the **Touch** variant of the board (capacitive **CST816** controller on I2C:
`TP_SCL=GPIO41`, `TP_SDA=GPIO42`, address `0x15`), the settings menu can also be
driven **by finger** — the three physical buttons keep working in parallel:

| Gesture | Action |
|---|---|
| Tap anywhere (menu closed) | open the settings menu (like PLUS short press) |
| Tap a row | select that row |
| Tap the selected row | activate it (enter edit / execute action) |
| While editing: tap left third / right third | value −1 / value +1 |
| While editing: tap the middle | confirm & save |
| Tap the title area or the bottom bar | back / exit menu |

### Touch navigation diagram (240x240 screen)

```
+--------------------------------------------------+  y=0
|                     MENU                         |  <- tap here = back / exit
+--------------------------------------------------+  y=24
| Backlight                                  3     |
| Max conn                                     2   |
| LED                                         on   |
| Autospin                                    off  |  rows: 19 px each, y=28..218
| Autocatch                                   off  |  tap a row = select it
| Log level                                   3    |  tap the selected row = activate
| Advertise                                   on   |  (enter edit / execute action)
| PGP profile                                 0    |
| GUI color                                   1    |
| Screensaver                                30s   |
+--------------------------------------------------+
|  PWR ^        PLUS v        OK = save            |  <- bottom bar: tap = back / exit
+--------------------------------------------------+  y=227..240

While EDITING a value (row highlighted, value shown as <...>):

+--------------------------------------------------+
| Backlight                                 <2>    |
+---------------+---------------+------------------+
|  tap here     |  tap here     |  tap here        |
|  value -1     |  confirm/save |  value +1        |
|  (x < 80)     |  (80..160)    |  (x > 160)       |
+---------------+---------------+------------------+

Menu closed: any tap on the screen opens the menu.
Physical buttons (PLUS / PWR / BOOT) keep working exactly as before,
in parallel with touch.
```

The firmware **probes the CST816 on I2C at boot**: on the plain
ESP32-S3-**LCD**-1.54 (no touch panel) it simply logs "no touch controller" and
everything keeps working with the buttons only — same firmware binary for both
boards. Menu rows are 19 px tall (10 visible rows) so they are easy to hit with
a finger.

### Notes
- On battery, press the PWR button once to power on (the firmware latches BAT_EN/GPIO2, so the board keeps running when USB is unplugged). On battery alone the device still deep-sleeps after 60s without a connection (by design); while USB is connected, charging is detected and the device stays on.
- If pairing ever gets stuck ("pairing in progress" in Pokémon GO): forget "Pokemon GO Plus" in the phone's Bluetooth settings (a stale bond blocks re-pairing on Android 16+), then pair again.
- See [docs/TEST-ESP32S3-LCD-1.54.md](docs/TEST-ESP32S3-LCD-1.54.md) for the hardware test checklist.

## Commands (original ESP-IDF 4.3 flow)
Build
```
idf.py build
```

Flash
```
idf.py -b 115200 -p <PORT> flash
```

Monitor
```
idf.py monitor -p <PORT>
```

## Links
Go Plus emulator\
https://github.com/yohanes/pgpemu

ESP32 TFT Display library\
https://github.com/loboris/ESP32_TFT_library

## Credits & thanks
- **[yohanes](https://github.com/yohanes)** — original [pgpemu](https://github.com/yohanes/pgpemu) ESP32 Pokémon GO Plus emulator.
- **[tristannottelman](https://github.com/tristannottelman)** — [Sulpog](https://github.com/tristannottelman/Sulpog), the fork this project is based on.
- **[loboris](https://github.com/loboris)** — ESP32 TFT display library.
- **[shortcuts/pgpemu](https://github.com/shortcuts/pgpemu)** — companion app / control GATT service spec.
- **[Jesus805](https://github.com/Jesus805)** + **[tinyhack](https://tinyhack.com/2018/11/21/reverse-engineering-pokemon-go-plus/)** — Pokémon GO Plus reverse engineering and [Suota-Go-Plus](https://github.com/Jesus805/Suota-Go-Plus) key-extraction app (see the `suota-go-plus-modern` submodule for the Android 17 fork).
- **[Waveshare](https://www.waveshare.com)** — ESP32-S3-LCD-1.54 board.
- **[omlet05](https://github.com/omlet05)** — ESP32-S3 Waveshare port (this branch `port/esp32s3-waveshare-1p54`): on-screen menus, battery management, display profiles.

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
