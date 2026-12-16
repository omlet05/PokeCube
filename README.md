# Sulpog
Pokemon GO Plus emulator using ESP32 with display (fork).

This project is a DIY clone of the Pokémon Go Plus device, designed to interact with the Pokémon Go app. It uses an ESP32 board as its core, leveraging its Bluetooth capabilities to communicate with the mobile game. 

![Waveshare ESP32-S3-LCD-1.54](Waveshare-ESP32-S3-LCD-1.54.jpg "Waveshare ESP32-S3-LCD-1.54")

![Waveshare ESP32-S3-LCD-1.54 details (buttons, LCD, connectors)](Waveshare-ESP32-S3-LCD-1.54-details.jpg "ESP32-S3-LCD-1.54 details")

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
* Setting: toggle between multiple PGP secrets (hold 'display on/off' and press power button)

## Known issues
* ~~Battery will drain in sleep mode (unfortunately, you cannot turn the ESP32 off)~~
* ~~Buttons on the 3D printed case are very fragile~~

## Requirements
Below is a comprehensive list of the components needed to build your own Sulpog.

### Board
The heart of the project, providing Bluetooth connectivity, processing power, and GPIO pins for interfacing with other components.

On branch `port/esp32s3-waveshare-1p54`: [Waveshare ESP32-S3-LCD-1.54](https://www.waveshare.com/esp32-s3-lcd-1.54.htm) (240x240 LCD, BLE 5, battery header).
Original: [LilyGO TTGO T-Display with TFT Display](https://aliexpress.com/item/33048962331.html)

### Case
Although not an electronic component, a custom-designed 3D printed case can house the ESP32 and other components.

[Large case, 852540 by Stevesch](https://www.thingiverse.com/thing:4183337)

@rhuba8324 has developed an improved version of the case for the TTGO T-Display, addressing some known issues. This includes the following improvements:

* This case has been revised to better withstand the USB-C cable being pulled out and accommodates T-Displays with screens in slightly different positions.
* A slot for a switch button has been added to the case.
* The buttons have been reinforced to prevent them from breaking easily during use.

[Alternative case by @rhuba8324](https://www.printables.com/model/817468-ttgo-t-display-cases)

### Battery
A battery such as MakerFocus 4pcs 3.7V Lithium Rechargeable Battery JST1.25 Connector 2pin, 952540 3.7V 1000mAh Battery with Protection Board and Insulated Rubber Tape Compatible with ESP32 Development Board.

[MakerFocus 3.7V Lithium Rechargeable Battery](https://www.amazon.com/dp/B07CXNQ3ZR/ref=cm_sw_em_r_mt_dp_U_0XovEbVB7EPGM)

## Get started
Use [Suota-Go-Plus](https://github.com/Jesus805/Suota-Go-Plus) to extract the keys. Download and install the APK Suota Go+ 1.0 from there and follow the instructions at the bottom. If you get an error at step 10, pair the device manually, then it works.

Add the keys in [main/secrets.c](main/secrets.c).

Install [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/release-v4.3/esp32/get-started/index.html) and use version 4.3. Newer versions are not tested and might not work correctly.

I will not explain here how to build and flash, as it is documented in the guide above.

Run command to get a config file.
```
idf menuconfig
```

The TTGO T-Display should be selected by default. To change it, select 'TFT_display_configuration', then 'Select predefined display configuration' and choose the device you have. You can now build and flash the software.

Device specific configuration can be changed in [components/tft/tftspi.h](components/tft/tftspi.h).

## Commands
Build
```
idf build
```

Flash
```
idf -b 115200 -p <PORT> flash
```

Monitor
```
idf monitor -p <PORT>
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

---

## Portage ESP32-S3 — Waveshare ESP32-S3-LCD-1.54 (240x240)

Une branche `port/esp32s3-waveshare-1p54` porte le projet sur la carte
**Waveshare ESP32-S3-LCD-1.54** (ESP32-S3, écran 1.54" 240x240 ST7789, 262K couleurs,
2 micros, Wi-Fi 2.4GHz + BLE 5) avec **ESP-IDF v5.x** (testé avec v5.3.2).

### Changements principaux
- Build ESP-IDF v5 (CMake `idf_component_register`), cible `esp32s3` via `sdkconfig.defaults.esp32s3`.
- Pilote SPI : le driver « lobo » (accès direct aux registres, incompatible S3) est remplacé
  par le driver `spi_master` standard d'ESP-IDF (transferts DMA par blocs) dans `components/tft/tftspi.c`.
- Nouveau profil d'affichage `EXAMPLE_DISPLAY_TYPE4` (240x240, offsets 0) dans `components/tft/tftspi.h` :
  - LCD : CS=GPIO21, DC=GPIO45, RST=GPIO40, MOSI=GPIO39, SCK=GPIO38, rétroéclairage=GPIO46
  - Boutons : PLUS=GPIO4 (couleur GUI), PWR=GPIO5 (display on/off, switch profil au boot) ; BOOT=GPIO0 réservé au bootloader. Pas de LED utilisateur.
  - Batterie : mesure ADC sur **GPIO1 (ADC1_CH0)** via le pont diviseur 1/2 (x2) de la carte, API `esp_adc` oneshot (lecture 12 bits ramenée en 10 bits)
- BT : pile Bluedroid (`CONFIG_BT_BLUEDROID_ENABLED=y`) avec features BLE 4.2 activées.
- La GUI existante s'adapte automatiquement car elle utilise `_width`/`_height` (240x240 ici).

### Build
```bash
. ~/esp-idf-v5.3.2/export.sh   # ou votre installation ESP-IDF v5
idf.py set-target esp32s3      # applique sdkconfig.defaults.esp32s3 (display type 4)
idf.py build
idf.py flash monitor
```

### Notes
- Renseigner vos clés dans `main/secrets.c` (extraction via Suota-Go-Plus, voir plus haut).
- Boutons : **PLUS (GPIO4)** change la couleur de la GUI, **PWR (GPIO5)** allume/éteint l'écran
  et, maintenu au boot, change de profil PGP (comme sur le TTGO T-Display).
