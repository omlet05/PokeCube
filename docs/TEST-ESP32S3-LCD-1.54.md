# Flash & test on Waveshare ESP32-S3-LCD-1.54 / Touch-LCD-1.54

## 1. Prerequisites
- ESP-IDF v5.3.x installed (`. ~/esp-idf-v5.3.2/export.sh`)
- PGP keys filled in `main/secrets.c` (extracted with Suota-Go-Plus from a real GO Plus)
- Board powered over USB-C for most UI tests. **Sleep-related tests (Screensaver, Ready deep sleep, and their Auto lock) must run on battery (USB unplugged):** when USB is connected the board reports `charging` (vbat >= 4150 mV) and both the screensaver and the Ready deep-sleep countdown are paused.
- For touch tests (menu, lock, auto lock, language), use the **ESP32-S3-Touch-LCD-1.54** variant with the CST816S controller. On the plain LCD-1.54 the menu is buttons-only, **Lock screen** shows `n/a`, and **Auto lock** is a no-op.

## 2. Build + flash (safe)
```bash
cd Sulpog
git checkout port/esp32s3-waveshare-1p54
idf.py set-target esp32s3      # sdkconfig.defaults.esp32s3 -> display type 4, 16MB flash
idf.py build
# enter bootloader mode if automatic reset does not work:
# hold BOOT (GPIO0), press RESET, release BOOT, then flash
idf.py -p <PORT> flash monitor
```

**One-time partition erase:** boards moving from the old **1 MB** app partition to the current **1.5 MB (0x177000)** app table must be erased once before the first flash, otherwise the first flash can fail or behave oddly (the menu UI grew the binary past 1 MB):
```bash
idf.py -p <PORT> erase_flash   # one-time only; then flash again
```
(Cross-reference: README "Build & flash" note and the troubleshooting row "First flash fails or behaves oddly".)

Safe-boot / recovery notes:
- To recover a board that boots into a retained lock or a blank screen, re-enter the bootloader (hold **BOOT**, press **RESET**, release **BOOT**) and reflash. A full power cycle also clears a retained screen lock (the RTC magic no longer matches after power loss); an intentional **Power off** clears it too.
- Ready deep sleep always arms **PWR (GPIO5)** as a wake source before sleeping and refuses to sleep if that fails (`CLOCK: PWR wake setup failed ... staying awake`), so the board cannot enter a wake-source-less sleep. Wake with a short press on **PWR** (marker 9).
- A buttons-only board never stays trapped on a touch lock: if the touch controller is missing after wake, the retained lock is cleared at boot (`UI: touch unavailable after wake; clearing retained lock`).
- Do not publish the key/material lines emitted by the firmware when sharing logs.

## 3. Expected boot logs (serial monitor)
```text
UI: lock state at boot=0
NVS: backlight level=3
NVS: lang=0 auto_lock=0 menu_timeout=30 screensaver=30
SPI: display device added to spi bus (1)
SPI: display init...
TOUCH: CST816S touch controller found: chip_id=0x.. SCL=41 SDA=42 RST=47 INT=48
TOUCH: [touch task start] available=1
UI: render mode=3
PGPEMU: advertising start successfully
```

*The exact ordering of these lines is **not guaranteed**:* the BLE advertising-start callback (`PGPEMU: advertising start successfully`) and the display render/touch callbacks (`UI: render mode=...`, `TOUCH: ...`) run in concurrent tasks, so their log lines can interleave in any order. Treat the block above as the set of expected lines, not a strict sequence.

- `UI: lock state at boot=1` appears instead of `=0` when a screen lock was retained across a Ready deep sleep (see Auto lock / Lock screen).
- On the plain LCD variant, `TOUCH: no touch controller on I2C (buttons only)` is expected and the physical buttons remain available.
- `NVS: lang=<0|1> auto_lock=<0|1> menu_timeout=<s> screensaver=<s>` reflects the persisted settings — use it to confirm persistence after a reboot.

## 4. UI and hardware test checklist

### 4.1 Home screen & session clock
- [ ] Home screen is clean at 240x240: status/profile at the top, three aligned stat columns, battery at the bottom right.
- [ ] **Ready and Connecting never show a central `60:00` session clock.** The session `MM:SS` clock appears only after a successful connection (Connected state).
- [ ] While connected, watch the session clock for at least 10s: **no white flash** of the central region or full screen at 1 Hz, and the stats/labels remain stationary. Only the fixed-width clock glyph cells are replaced; stats redraw only when a value changes.
- [ ] Ready countdown appears only in the bottom bar and starts at 60 rather than 61/62. Connecting does not run the Ready deep-sleep countdown during pairing.

### 4.2 Settings menu — 17 rows, one-tap activation, explicit Back hit boxes
- [ ] Tap the home screen: the settings menu opens (`UI: menu open`, `render mode=1`). Leave it open for at least 5s: no clock, stats, battery, countdown, or overlay draws over it.
- [ ] The list shows **six 30px rows** (y=28..208) with a `first-last/17` page indicator. Touch **^** / **v** (bottom bar) scroll through all **17 rows** and update the visible range; the explicit **Back** button exits without a physical button.
- [ ] **One-tap activation:** tapping a row once opens its editor/action directly (`UI: touch row=<n>` then `UI: activate row=<n> ...`); there is no select-then-tap-again step.
- [ ] **Explicit Back hit boxes only:** in the list, only the drawn bottom **^ / Back / v** buttons respond — the title area and unused space are inert. In an editor, only the top-right **Back** rectangle and the **− / OK / +** buttons respond — the title and bottom hint are inert.
- [ ] The 17 rows, in order: **Backlight, Max conn, LED, Autospin, Autocatch, Log level, Advertise, PGP profile, GUI color, Language, Screensaver, Menu timeout, Auto lock, Lock screen, Power off, Restart, Exit.**

### 4.3 Backlight — live preview / cancel / OK
- [ ] Tap **Backlight** once: its editor opens directly and does not return Home.
- [ ] Both touch **−/+** and the physical buttons change brightness **immediately** (live preview) without saving; logs show `UI: edit row=0 value=<v> preview=<p> saved=<s>`.
- [ ] **Back** (top-right) cancels: the preview is discarded and the saved level restored (`UI: backlight preview cancelled, restored=<s>`).
- [ ] **OK** saves the displayed level (`UI: apply row=0 ...` then `UI: backlight saved level=<v>`) and persists it to NVS.
- [ ] Level 0 keeps the last visible preview so the editor stays on screen until **OK**; only **OK** actually turns the screen off.

### 4.4 Value editors & actions
- [ ] **Max conn** wraps only within 1..6 and never displays or saves 0.
- [ ] **Power off** and **Restart** open a confirmation screen. **NO** (or **Back**) cancels; **YES** executes only after explicit confirmation.
- [ ] PWR short cycles `3 -> 2 -> 1 -> off`; PWR wakes at level 3. No white/blank screen with an invisible active menu remains after off/wake.

### 4.5 Screensaver & Menu timeout
- [ ] **Screensaver** (off/10s/30s/60s/2min): while **connected and on battery**, each input resets the timer and the screen stays on; leaving it untouched turns the screen off to protect the battery. (Paused while USB is connected and while not connected.)
- [ ] **Menu timeout = off:** open the menu and leave it — it never closes on its own.
- [ ] **Menu timeout = 10/30/60/120** (120 shown as `2min`): with the menu open, each touch/button **resets** the idle timer (activity reset); stop interacting and after the chosen delay the log shows `UI: menu inactivity timeout, returning home` then `UI: menu close (inactivity timeout)`, and the menu returns **Home**.
- [ ] **Confirmation cancellation:** open **Power off**/**Restart** (confirmation screen), then let the menu timeout fire — the confirmation is cancelled and the menu returns Home (no power off/restart happens).
- [ ] **Backlight preview restore:** open **Backlight**, change the level (live preview), then let the menu timeout fire — the preview is cancelled and the saved level restored (`UI: backlight preview cancelled on menu close, restored=<s>`).
- [ ] **Persisted:** set **Menu timeout** to each of off/10/30/60/120, reboot, and confirm the boot log `NVS: ... menu_timeout=<value> ...` matches.

### 4.6 Auto lock (off/on, persisted, both wake paths)
- [ ] Requires the touch variant (no-op on the plain LCD). Default is **off** (`NVS: ... auto_lock=0 ...`).
- [ ] Set **Auto lock = on**: log `UI: auto lock=1`.
- [ ] **Screensaver wake:** while **connected and on battery**, set **Screensaver = 10s** and stop interacting. After ~10s the log shows `UI: auto lock before sleep: screensaver` and the screen turns off. Press **PWR** to wake: the **lock screen** is shown directly (`render mode=4`), because the lock was applied just before the screen went off.
- [ ] **Ready deep-sleep wake:** on **battery** (USB unplugged) in **Ready**, leave the board untouched for 60s. The log shows `CLOCK: PWR wake enabled on GPIO5 (low)`, `CLOCK: Ready inactivity timeout, entering deep sleep`, and `UI: auto lock before sleep: ready-depth-sleep` (emitted in this order: the PWR wake source is armed first, before the lock and screen-off). Press **PWR** to wake: boot shows `UI: lock state at boot=1` and the **lock screen** remains.
- [ ] **Auto lock = off:** repeat both paths and confirm no lock is applied — wake returns to Home, not the lock screen.
- [ ] **Persisted:** reboot and confirm `NVS: ... auto_lock=1 ...` (or `0`) matches the last setting.
- [ ] Unlock with a continuous 3s hold (see 4.8).

### 4.7 Language (English/Francais, persisted, ASCII-only French)
- [ ] Default is **English** (`NVS: ... lang=0 ...`). Open **Language** and switch to **Francais**: log `UI: language=fr`; all menu labels switch to French.
- [ ] **ASCII-only French:** French screens use no accents — e.g. `Luminosite`, `Conn. max`, `Spin auto`, `Capture auto`, `Niveau log`, `Diffusion`, `Profil PGP`, `Couleur GUI`, `Langue`, `Veille`, `Delai menu`, `Verrou auto`, `Verrouillage`, `Eteindre`, `Redemarrer`, `Quitter`; title `REGLAGES`, **Back** = `Retour`, on/off = `oui`/`non`. No garbled or missing glyphs appear (the embedded font is ASCII-only).
- [ ] Switch back to **English**: log `UI: language=en`.
- [ ] **Persisted:** reboot and confirm `NVS: ... lang=1 ...` (French) or `lang=0` (English) matches; the menu opens in the persisted language. (Serial logs stay in English regardless.)

### 4.8 Manual screen lock (3s hold)
- [ ] Select **Lock screen**: `UI: screen locked; continuous touch for 3000 ms unlocks` and `render mode=4` appear. Short taps, PLUS, and PWR shortcuts do not open the menu or change settings.
- [ ] Touch and release before 3s: the log shows `UI: unlock hold cancelled at <n>%`, the progress bar returns to zero, and the screen stays locked. A continuous 3s hold shows `UI: screen unlocked` and returns Home without opening the menu.
- [ ] Lock again and let Ready deep sleep trigger: after PWR wake, `UI: lock state at boot=1` and the lock screen remain. PWR can wake but not unlock. Backlight on lock/sleep wake: a **nonzero** saved level is preserved; a saved level of **0** wakes at the default **level 3** and that default is then persisted to NVS. Intentional power off clears the retained lock.

### 4.9 Deep sleep & wake
- [ ] A finger held on the panel while waking the board does not generate a phantom tap.
- [ ] Leave the board untouched for 60s in Ready **on battery**: the log shows `CLOCK: PWR wake enabled on GPIO5 (low)` then `CLOCK: Ready inactivity timeout, entering deep sleep`, with no `esp_sleep_pd_config` assert. A short press on the middle PWR button (marker 9) wakes the board and the USB serial port re-enumerates.

### 4.10 Touch calibration
- [ ] Touch calibration matches the display: top-left, top-right, bottom-left, and bottom-right taps report coordinates on the corresponding side. The conversion is `display_x = 239 - raw_y`, `display_y = raw_x`.

### 4.11 Battery
- [ ] Battery icon shows a sane percentage and charging bolt when USB is connected; `LOW` disappears after a full redraw when the warning condition clears.

### 4.12 BLE pairing
- [ ] BLE pairing with Pokémon GO still works. On Android 16+, if pairing gets stuck, forget "Pokemon GO Plus" in the phone's Bluetooth settings (stale bond), then pair again.
- [ ] Virtual center button: emulated automatically (auto_button_task).

## 5. Troubleshooting
- `assert failed` at boot on SPI => wrong port or wiring, check CS=21/DC=45/RST=40.
- Black screen => check backlight GPIO46 and PWR wake; if colors are wrong, validate the panel color order with a test pattern before changing `TFT_RGB_BGR`.
- Touch not detected => confirm the Touch variant, CST816S reset GPIO47, I2C GPIO41/42, address 0x15, and the boot log chip ID.
- Immediate deep sleep => check battery level and `charging` detection; keep USB connected during UI tests (sleep/auto-lock tests need battery power).
- Board wakes to a lock screen you cannot pass => hold one finger anywhere for 3s; if touch is unavailable the retained lock is cleared at boot. A full power cycle also clears it.
- Menu closed or screen turned off unexpectedly => that is the Menu timeout or Screensaver firing; set them to `off` while testing other features.
- BLE not advertising => check `CONFIG_BT_BLUEDROID_ENABLED=y` and `CONFIG_BT_BLE_42_FEATURES_SUPPORTED=y` in sdkconfig.
- Pairing stuck => forget the device on the phone (stale bond), keep USB plugged, retry.

## 6. Companion app (shortcuts/pgpemu)
- Flash, then open the companion app from [pgpemu.shrtcts.fr](https://pgpemu.shrtcts.fr/index.html) / [github.com/shortcuts/pgpemu](https://github.com/shortcuts/pgpemu). The board appears in the scan (control service UUID advertised in the scan response).
- Connect: the app runs GET_DEVICE_INFO / GET_GLOBAL_SETTINGS / GET_LED_STATE / GET_BATTERY / GET_CLIENT_SUMMARY / diagnostics (runtime stats, task list, client states as UTF-8 text).
- Settings (max connections 1..6, autospin, catch mode, LED, log level) persist in NVS across reboots.
- The 5s settings overlay never covers the full menu or lock screen; it is discarded in both modes.
- FORGET_PAIRINGS clears all BLE bonds on the device.
