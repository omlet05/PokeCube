# Sulpog
Pokémon GO Plus emulator using ESP32 with display (fork).

This project is a DIY clone of the classic **Pokémon GO Plus** accessory (not the "GO Plus +"), designed to interact with the Pokémon GO app. It uses an ESP32 board as its core, leveraging its Bluetooth capabilities to communicate with the mobile game.

![Waveshare ESP32-S3-LCD-1.54](Waveshare-ESP32-S3-LCD-1.54.jpg "Waveshare ESP32-S3-LCD-1.54")

![Waveshare ESP32-S3-LCD-1.54 details (buttons, LCD, connectors)](Waveshare-ESP32-S3-LCD-1.54-details.jpg "ESP32-S3-LCD-1.54 details")

### Board layout — the circled numbers on the image above

| № | Board part | GPIO / action in this firmware |
|---|------------|-------------------------------|
| 1 | ESP32-S3R8 module (back side) | main MCU, 16 MB flash + 8 MB PSRAM |
| 2 | USB-UART bridge chip | USB serial / flashing |
| 3 | NS4150B audio amplifier | speaker output (⑯) |
| 4 | ES8311 audio codec | speaker + microphones |
| 5 | ES7210 battery charge/management | LiPo charge via ⑬, battery level on GPIO1 (ADC) |
| 6 | QMI8658 6-axis IMU | motion sensing (unused by the emulator) |
| 7 | power / charging circuitry | BAT_EN latch on GPIO2 |
| **8** | **PLUS button** | **GPIO4** — short press: settings overlay 5 s; long press: cycle GUI color; in Pokémon GO: the GO Plus button (spin/catch) |
| **9** | **PWR button** | **GPIO5** — short press: cycle backlight `3→2→1→0→screen off`; long press ≥1.2 s: screen on/off; ≥4 s: power off (battery latch); hold at boot: switch PGP profile |
| **10** | **BOOT button** | **GPIO0** — hold + reset = bootloader/download mode (flashing); otherwise unused |
| 11 | MIC1 / MIC2 (dual microphones) | audio input (unused by the emulator) |
| 12 | TF card slot | external storage (unused by the emulator) |
| 13 | USB Type-C port | power + charging + flashing/debug |
| 14 | MX1.25 battery header (BAT) | 3.7 V LiPo, charge + discharge |
| 15 | LCD FPC connector | 1.54" 240×240 ST7789 (CS=21, DC=45, RST=40, MOSI=39, SCK=38, backlight=46) |
| 16 | MX1.25 speaker header (SPK) | audio output (unused by the emulator) |
| 17 | display FPC (back side) | same LCD panel |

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
idf.py -p /dev/ttyACM0 flash monitor
```

Device-specific pin configuration lives in [components/tft/tftspi.h](components/tft/tftspi.h) (profile `EXAMPLE_DISPLAY_TYPE == 4`) and [main/pgpemu.h](main/pgpemu.h).

### Waveshare ESP32-S3-LCD-1.54 pinout used
| Function | GPIO |
|---|---|
| LCD (ST7789 240x240 SPI) | CS=21, DC=45, RST=40, MOSI=39, SCK=38, backlight=46 |
| Buttons | PLUS=4 (short press: settings overlay, long press: GUI color), PWR=5 (see below), BOOT=0 (bootloader) |
| Battery sense (MX1.25 LiPo, 200K/100K divider x3) | GPIO1 = ADC1_CH0 |
| Battery power latch (BAT_EN) | GPIO2 (driven HIGH at boot to keep the board powered from the LiPo) |

### Buttons and power (Waveshare board)
- **PWR short press**: cycles the LCD backlight level `3 -> 2 -> 1 -> 0 (backlight off, screen still on) -> screen off`; pressing again while off turns the screen back on at level 3. The level is persisted in NVS.
- **PWR long press (>= 1.2 s)**: toggles the screen on/off immediately (backlight follows).
- **PWR very long press (>= 4 s)**: powers the board off by releasing the battery latch (only effective on battery; on USB the board stays powered).
- **Hold PWR at boot** + reset: switches the PGP profile (secrets slot).
- **PLUS short press**: shows the settings overlay on the LCD for 5 s (BT state, battery %/mV/charging, max connections, LED, autospin/autocatch, log level, backlight level, profile). The overlay also appears automatically for 5 s whenever a setting is changed from the companion app.
- **PLUS long press**: cycles the GUI color.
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
- **Companion app support**: a control GATT service (`bbe87709-5b89-4433-ab7f-8b8eef0d8e40`, command `...41` write / response `...42` indicate / event `...43` notify) compatible with the [shortcuts/pgpemu companion app](https://github.com/shortcuts/pgpemu). Supported ops: HELP, GET_DEVICE_INFO, GET_GLOBAL_SETTINGS, GET_RUNTIME_STATS (uptime/battery/charging), GET_LED_STATE, ADVERTISE_START/STOP, RESTART. The control service UUID is advertised in the scan response so the app can find the device.
- The existing GUI adapts automatically to 240x240 (it uses `_width`/`_height`).

### Companion app compatibility (pgpemu)
This port implements the **control GATT service** of the [pgpemu](https://pgpemu.shrtcts.fr/index.html) project ([shortcuts/pgpemu](https://github.com/shortcuts/pgpemu) on GitHub), so its Android companion app can connect and manage the device:

- Service `bbe87709-5b89-4433-ab7f-8b8eef0d8e40` (advertised in the scan response so the app's scan filter finds it)
- Command char `...41` (write, request = `[opcode][payload]`), response char `...42` (indicate, `[status][opcode][payload]`), event char `...43` (notify, `[seq][type][slot]`)
- Supported: HELP, GET/SET global settings (persisted in NVS), GET_DEVICE_INFO, GET_RUNTIME_STATS / GET_TASK_LIST / GET_CLIENT_STATES (UTF-8 text reports), GET_CLIENT_SUMMARY, GET_BATTERY, GET_LED_STATE, ADVERTISE_START/STOP, SET_MAX_CONNECTIONS, autospin/autocatch toggles, SET_CATCH_MODE, SET_LOG_LEVEL, FORGET_PAIRINGS, RESTART. OTA/provisioning return proper error codes.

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
