# Flash & test on Waveshare ESP32-S3-LCD-1.54 (sku 33869)

## 1. Prerequisites
- ESP-IDF v5.3.x installed (`. ~/esp-idf-v5.3.2/export.sh`)
- PGP keys filled in `main/secrets.c` (extracted with Suota-Go-Plus from a real GO Plus)
- Board powered over USB-C (on battery alone it deep-sleeps after 60s without a connection)

## 2. Build + flash
```bash
cd Sulpog
git checkout port/esp32s3-waveshare-1p54
idf.py set-target esp32s3      # sdkconfig.defaults.esp32s3 -> display type 4, 16MB flash
idf.py build
# enter bootloader mode: hold BOOT (GPIO0), press RESET, release BOOT
idf.py -p /dev/ttyACM0 flash monitor
```

## 3. Expected boot logs (serial monitor)
```
SPI: display device added to spi bus (1)
SPI: display init...
SPI: Done
PGPEMU: keys loaded: key[0..3]=... blob[0..3]=... mac=...
GPIO: Initialising button..
PGPEMU: ... advertising start successfully
```
Then the 240x240 screen lights up (backlight GPIO46) with the GUI (pokeball / stats / timer / battery).

## 4. Test checklist
- [ ] Screen shows the GUI (no black/garbled screen)
      - if black: check backlight GPIO46, else lower DEFAULT_SPI_CLOCK (40MHz -> 26MHz in tftspi.h)
      - if colors are wrong: try TFT_RGB_BGR 0x08
- [ ] PLUS button (GPIO4): changes the GUI color
- [ ] PWR button (GPIO5): display on/off; held at boot = switch PGP profile
- [ ] MX1.25 battery: battery icon top-right shows a sane percentage (~3.7V = ~50-60%)
      - USB plugged: reading > BATTERY_MAX+BATTERY_OFFSET => "charging", no deep sleep
- [ ] BLE pairing with Pokémon GO: the phone sees "Pokemon GO Plus"
      - on Android 16+: if pairing gets stuck, forget "Pokemon GO Plus" in the phone's
        Bluetooth settings (stale bond), then pair again
- [ ] Virtual center button: emulated automatically (auto_button_task)

## 5. Troubleshooting
- `assert failed` at boot on SPI => wrong port or wiring, check CS=21/DC=45/RST=40
- immediate deep sleep => battery below threshold or `charging` misdetected (adjust BATTERY_MIN/MAX in main/pgpemu.h)
- BLE not advertising => check CONFIG_BT_BLUEDROID_ENABLED=y and CONFIG_BT_BLE_42_FEATURES_SUPPORTED=y in sdkconfig
- pairing stuck => forget the device on the phone (stale bond), keep USB plugged, retry

## 6. Companion app (shortcuts/pgpemu)
- Flash, then open the companion app from [pgpemu.shrtcts.fr](https://pgpemu.shrtcts.fr/index.html) / [github.com/shortcuts/pgpemu](https://github.com/shortcuts/pgpemu) — the board appears in the scan (control service UUID advertised in the scan response).
- Connect: the app runs GET_DEVICE_INFO / GET_GLOBAL_SETTINGS / GET_LED_STATE / GET_BATTERY / GET_CLIENT_SUMMARY / diagnostics (runtime stats, task list, client states as UTF-8 text).
- Settings (max connections up to 6, autospin, catch mode, LED, log level) persist in NVS across reboots.
- FORGET_PAIRINGS clears all BLE bonds on the device.
