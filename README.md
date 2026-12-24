# PokéCube

![PokéCube logo](docs/assets/pokecube-logo.svg)

Pokémon GO Plus emulator for the **Waveshare ESP32-S3-Touch-LCD-1.54** (branch `port/esp32s3-waveshare-1p54`).

PokéCube is a DIY clone of the classic **Pokémon GO Plus**, with **prewritten support for the Pokémon GO Plus + (`PGP+`)** matched automatically per profile slot. It uses the ESP32-S3's Bluetooth LE to talk to Pokémon GO and its 1.54" 240x240 touch screen as a full on-device UI: live stats, session clock, battery gauge, 15 themes, and a touch/button settings menu.

![Waveshare ESP32-S3-LCD-1.54](Waveshare-ESP32-S3-LCD-1.54.jpg "Waveshare ESP32-S3-LCD-1.54")
![Waveshare ESP32-S3-LCD-1.54 details (buttons, LCD, connectors)](Waveshare-ESP32-S3-LCD-1.54-details.jpg "ESP32-S3-LCD-1.54 details")

---

## 1. Hardware & buttons

**[Waveshare ESP32-S3-Touch-LCD-1.54](https://www.waveshare.com/esp32-s3-lcd-1.54.htm)** — ESP32-S3R8, 1.54" 240x240 ST7789 LCD, capacitive **CST816S** touch panel, 3.7V MX1.25 LiPo battery, and case included. Plain non-touch **LCD-1.54** boards are also supported automatically at boot.

| Marker | Button | GPIO | Role |
|---|---|---|---|
| **8** | **PLUS** | **GPIO4** | GO Plus button; short press opens Settings, long press cycles GUI color / confirms |
| **9** | **PWR** | **GPIO5** | Power / backlight / Back |
| **10** | **BOOT** | **GPIO0** | Short press = **OK in value editor only** (inert elsewhere); hold + reset = bootloader |

<details>
<summary>Full pinout (Waveshare ESP32-S3-Touch-LCD-1.54)</summary>

| Function | GPIO |
|---|---|
| LCD (ST7789 240x240 SPI) | CS=21, DC=45, RST=40, MOSI=39, SCK=38, backlight=46 |
| Touch (CST816S, I2C, addr 0x15) | SCL=41, SDA=42, RST=47, INT=48 |
| Buttons | PLUS=4, PWR=5, BOOT=0 |
| Battery sense (`BAT_ADC`, 1/3 divider) | GPIO1 (`ADC1_CH0`) |
| Battery power latch (`BAT_EN`) | GPIO2 (held HIGH at boot) |
| Charger status (`CHG_STAT`, ETA6098) | GPIO3 (active low, internal pull-up) |

</details>

---

## 2. Quick start

### Prerequisites
- **ESP-IDF v5.x** (tested with **v5.3.2**).
- Device keys placed in `main/secrets.c` (copy [main/secrets.c.example](main/secrets.c.example); **never commit `main/secrets.c`**).

### Build & flash
```bash
. ~/esp-idf-v5.3.2/export.sh
idf.py set-target esp32s3
idf.py build
# Hold BOOT (GPIO0), press RESET, release BOOT. First flash only: idf.py -p /dev/ttyACM0 erase_flash
idf.py -p /dev/ttyACM0 flash monitor
```

### Keys & multi-slot model matching (`P0–P5`)
`main/secrets.c` holds up to **6 slots** (`P0–P5`), automatically matched to their model at boot (`pgp_slots_scan()`):
- **Classic Pokémon GO Plus (`PGP`)**: extract `MAC`, `DEVICE_KEY`, and `BLOB` with [Suota-Go-Plus-Modern](https://github.com/omlet05/Suota-Go-Plus-Modern/releases) (`suota-go-plus-modern` submodule, Android 17+ compatible; keys JSON saved to `Android/data/com.coderjesus.suota_pgp/files/SuotaPgp/`).
- **Pokémon GO Plus + (`PGP+`, prewritten)**: configure `MAC`, `PGP_PP_CERT`, and `PGP_PP_PRIV_KEY` (see [docs/PGP-PLUS-PLUS.md](docs/PGP-PLUS-PLUS.md)).
- **Empty slots** are skipped at boot and in Settings; if no slot has keys, the screen shows `NO KEYS` and BLE advertising stays off.

---

## 3. Documentation

| Guide | Contents |
|---|---|
| [docs/UI-GUIDE.md](docs/UI-GUIDE.md) | Home screen, 18-row Settings menu, Backlight live editor, Lock screen, button navigation, NVS persistence |
| [docs/THEMES.md](docs/THEMES.md) | All 15 visual themes & color palettes |
| [docs/PGP-PLUS-PLUS.md](docs/PGP-PLUS-PLUS.md) | Pokémon GO Plus + (`PGP+`) dump requirements, slot config, and model-matched runtime |
| [docs/POWER-AND-COMPANION.md](docs/POWER-AND-COMPANION.md) | Sleep, two-tap-to-wake, battery safety, Companion BLE app, and Troubleshooting |
| [docs/BATTERY.md](docs/BATTERY.md) | Battery ADC calibration, `CHG_STAT`, and low-voltage cutoff details |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Module map, dual-model BLE/crypto dispatch, and FreeRTOS task architecture |
| [docs/TEST-ESP32S3-LCD-1.54.md](docs/TEST-ESP32S3-LCD-1.54.md) | Hardware verification checklist |

---

## 4. Links, credits & license

- Original Go Plus emulator: https://github.com/yohanes/pgpemu
- Base fork (Sulpog): https://github.com/tristannottelman/Sulpog
- Companion app / control service: https://github.com/shortcuts/pgpemu
- Key extraction app (Android 17 fork): https://github.com/omlet05/Suota-Go-Plus-Modern
- Display library: https://github.com/loboris/ESP32_TFT_library
- Reverse engineering credits: [Jesus805](https://github.com/Jesus805) & [tinyhack](https://tinyhack.com/2018/11/21/reverse-engineering-pokemon-go-plus/)

Developed with AI assistance and verified end-to-end on real hardware (Waveshare ESP32-S3-Touch-LCD-1.54, Google Pixel 10 Pro XL / Android 17 beta, Redmi Note 7 / Android 12, and a real Pokémon GO Plus).

[![ko-fi](https://www.ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/omlet05)

**MIT License** — Copyright (c) PokéCube / pgpemu contributors.
