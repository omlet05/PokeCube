# Flash & test on Waveshare ESP32-S3-LCD-1.54 / Touch-LCD-1.54

## 1. Prerequisites
- ESP-IDF v5.3.x installed (`. ~/esp-idf-v5.3.2/export.sh`)
- PGP keys filled in `main/secrets.c` (extracted with Suota-Go-Plus from a real GO Plus)
- Board powered over USB-C for most UI tests. **Sleep-related tests (Screensaver, Ready deep sleep, and their Auto lock) must run on battery (USB unplugged):** actual `CHG_STAT` charging on GPIO3 OR the preserved `vbat >= 4150 mV` power heuristic pauses both the screensaver and the Ready deep-sleep countdown. See [BATTERY.md](BATTERY.md).
- For touch tests (menu, lock, auto lock, language), use the **ESP32-S3-Touch-LCD-1.54** variant with the CST816S controller. On the plain LCD-1.54 the menu is buttons-only, **Lock screen** shows `n/a`, and **Auto lock** is a no-op.

## 2. Build + flash (safe)
```bash
cd PokeCube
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
NVS: font_color=0 device=0 backlight=1 lang=0 auto_lock=0 menu_timeout=30 screensaver=30 theme=1
PGPEMU: profile P0 keys loaded
SPI: display device added to spi bus (1)
SPI: display init...
TOUCH: CST816S touch controller found: chip_id=0x.. SCL=41 SDA=42 RST=47 INT=48
TOUCH: [touch task start] available=1
UI: render mode=3
PGPEMU: advertising start successfully
```

*The exact ordering of these lines is **not guaranteed**:* the BLE advertising-start callback (`PGPEMU: advertising start successfully`) and the display render/touch callbacks (`UI: render mode=...`, `TOUCH: ...`) run in concurrent tasks, so their log lines can interleave in any order. Treat the block above as the set of expected lines, not a strict sequence.

- `UI: lock state at boot=1` appears instead of `=0` when a screen lock was retained across a Ready deep sleep (see Auto lock / Lock screen).
- The first v4 boot can log `NVS: migration v1 committed; backlight 3->1` (old factory maximum) or `backlight preserved` (0/1/2 or missing key) before the settings summary. Once marker `storage/ui_mig=1` exists, later boots do not repeat the migration log or rewrite a user-selected level 3.
- On the plain LCD variant, `TOUCH: no touch controller on I2C (buttons only)` is expected and the physical buttons remain available.
- `NVS: font_color=<0..8> device=<0..5> backlight=<0..3> lang=<0|1> auto_lock=<0|1> menu_timeout=<s> screensaver=<s> theme=<0..14>` reflects the validated settings after defaults/clamps — use it to confirm persistence after a reboot. `theme`: 0=Classic, 1=Pokédex (the default when the key is missing/invalid), 2=GB Red-Blue, 3=GBC, 4=DMG, 5=Red, 6=Blue, 7=Yellow, 8=Gold, 9=Silver, 10=Crystal, 11=Ruby, 12=Sapphire, 13=Emerald, 14=Platinum. IDs 0..3 are frozen for backward compatibility; missing/invalid keys (including 15 or negative values) fall back to 1 and are logged explicitly.
- `NVS: committed seq=<n> keys=0x<mask>` appears once per successful actual commit, not for a no-op flush. Mask bits are 0=`font_color`, 1=`device`, 2=`backlight`, 3=`screensaver`, 4=`menu_to`, 5=`auto_lock`, 6=`lang`, 7=`theme`; use the sequence/mask to verify latest-snapshot coalescing and change-only writes.
- `BATTERY: raw=<adc> pin=<mV> vbat=<mV> percent=<n> chg=<0|1> power=<0|1> chg_stat=<0|1|-1> source=CHG_STAT|voltage-fallback` appears on the first sample, actual charge-state or combined-power transitions, and the first full-scale transition. `chg` drives CHG/the bolt; `power` is actual charging OR the preserved high-voltage heuristic. See [BATTERY.md](BATTERY.md).
- `PGPEMU: profile P<n> keys loaded` confirms the active slot has key material; `keys MISSING (advertising off)` means no slot is configured. **Key bytes and MAC addresses are never printed in logs** (only compared against zero internally).

## 4. UI and hardware test checklist

**Persistence-test timing:** when a checklist says “reboot” via an external reset/power cycle, wait for `NVS: committed seq=<n> keys=0x<mask>` (normally within 1 s; allow longer under heavy load or fault injection). Immediate Settings/companion restart, intentional power-off and deep-sleep flush tests are separate in §4.17. Sudden power loss is not a guaranteed commit barrier.

### 4.1 Home screen, fixed branding & session clock
- [ ] Home screen is clean at 240x240: three aligned stat columns, independent bottom connection-count/countdown/status/battery regions, and profile at the top right.
- [ ] **Fixed title in every state:** the top-left always reads exactly **`PokeCube`** in Ready, Connecting, Connected, and no-keys states. `Ready`/`Pret`, `Connecting`/`Connexion`, and `Connected`/`Connecte` never replace or overlap it. Repeat in **all 15 themes** (Classic, Pokedex, GB R-B, GBC, DMG, Red, Blue, Yellow, Gold, Silver, Crystal, Ruby, Sapphire, Emerald, Platinum); only Pokedex adds the drawn decor beside the same title (Master Ball with light halo left, red/yellow/green indicator trio right). Verify the symmetric white M is readable on the red bar, the halo does not touch the title cells, and Home/boot regional redraws never erase it; the lock screen has no Home header decor.
- [ ] **Secondary connection status:** the bottom-center region shows `Ready`/`Pret`, `Connecting`/`Connexion`, or `Connected`/`Connecte` in English and French without overlapping the title, left connection count/countdown, or right battery. The center Ready/Connecting hint and Connected `SESSION` label remain inside their own center band.
- [ ] **Ready and Connecting never show a central `60:00` session clock.** The session `MM:SS` clock appears only after a real transition to Connected. A duplicate Connected publication must not reset an already-running clock.
- [ ] While connected, watch the session clock for at least 10s: **no white flash** of the central region or full screen at 1 Hz, and the stats/labels remain stationary. Only the fixed-width clock glyph cells are replaced; stats redraw only when a value revision changes. There is **no whole-settings NVS commit every 10s** and no legacy `minute`/`second` reload.
- [ ] Ready countdown appears only in the bottom-left region and starts at 60 rather than 61/62. Connecting does not run the Ready deep-sleep countdown during pairing. Connection transitions leave the fixed title, profile, stat labels, and chrome stationary.
- [ ] **Unique connection count:** bottom-left shows active/max **physical** links across Pokémon GO and Companion. With a missing control-settings blob, factory **Max conn = 4** shows `0/4` initially (the boot splash can transiently show `0/4`). Connect one phone => `1/4`; add Companion on the same physical `conn_id` => still `1/4`, not `2/4`; connect a second physical phone/link => `2/4`. Lower Max conn to 1 while both remain connected => the display intentionally shows `2/1` (active links are not dropped). Disconnect one => `1/1`, then the last => `0/1`; restore Max conn 4 and verify `0/4`. Reconnect/disconnect a shared game+Companion link repeatedly: no stale intermediate count, false `Connected`, or missing final `Disconnected` may appear, and advertising resumes below the limit. A valid pre-existing NVS Max conn value (for example 1) must remain unchanged after upgrade. In Ready on battery the same region appends the `60s` countdown; on USB it appends `USB`. None of these texts overlaps the center status or battery.

### 4.2 Settings menu — 18 rows, one-tap activation, explicit Back hit boxes
- [ ] Tap the home screen: the settings menu opens (`UI: menu open`, `render mode=1`). Leave it open for at least 5s: no clock, stats, battery, countdown, or overlay draws over it.
- [ ] The list shows **six 30 px rows (29 px fill)** (y=28..208) with a `first-last/18` page indicator. Touch **^** / **v** (bottom bar) scroll through all **18 rows** and update the visible range; the explicit **Back** button exits without a physical button.
- [ ] **One-tap activation:** tapping a row once opens its editor/action directly (`UI: touch row=<n>` then `UI: activate row=<n> ...`); there is no select-then-tap-again step.
- [ ] **Explicit Back hit boxes only:** in the list, only the drawn bottom **^ / Back / v** buttons respond — the title area and unused space are inert. In an editor, only the top-right **Back** rectangle and the **− / OK / +** buttons respond — the title and bottom hint are inert.
- [ ] The 18 rows, in order: **Backlight, Max conn, LED, Autospin, Autocatch, Log level, Advertise, PGP profile, GUI color, Theme, Language, Screensaver, Menu timeout, Auto lock, Lock screen, Power off, Restart, Exit.**
- [ ] **Flicker-free (regional) navigation:** scrolling with **^**/**v** or the physical buttons repaints only the old/new 30 px rows (29 px fill) — no full-screen white flash; the title, separator and bottom buttons stay stationary. When the visible page changes, only the list region (y=28..208) and the page indicator are redrawn. A full repaint occurs only on layer transitions (open/close, list↔editor↔confirm, language/theme/color change).
- [ ] **Value-only publications:** change Max conn/LED/log/Advertise from the companion app, or Autospin/Autocatch on BTC, while the list is open. Only list rows (y=28..208) repaint; title, page indicator, separators, buttons and chrome do not flash. A simultaneous page/selection change is coalesced into one list pass. Ordinary touch/button activity alone causes no full-screen refresh.

### 4.3 Backlight — live preview / cancel / OK
- [ ] Tap **Backlight** once: its editor opens directly and does not return Home.
- [ ] Both touch **−/+** and the physical buttons change brightness **immediately** (live preview) without saving; logs show `UI: edit row=0 value=<v> preview=<p> saved=<s>`.
- [ ] **Back** (top-right) cancels: the preview is discarded and the saved level restored (`UI: backlight preview cancelled, restored=<s>`).
- [ ] **OK** queues the displayed level (`UI: apply row=0 ...` then `UI: backlight level=<v> NVS write requested; commit not confirmed`). After the `NVS: committed seq=...` completion record, reboot and verify `NVS: ... backlight=<v> ...`; also verify that an immediate Settings → Restart flushes it only after its checked lifetime flush succeeds.
- [ ] **BOOT short = contextual OK:** with an editor visible, a press shorter than 1.2 s logs `UI: BOOT OK row=<n>` and applies/saves exactly like touch OK or PLUS long. On Home, in the list, on confirmation, on the lock screen, and with the screen off/backlight 0, BOOT short is completely inert: no action and no activity-timer reset. BOOT long (≥1.2 s) is inert. Holding BOOT during reset still enters the bootloader.
- [ ] Level 0 keeps the last visible preview so the editor stays on screen until **OK**; only **OK** actually turns the screen off.

### 4.4 Value editors & actions
- [ ] **Max conn** wraps only within 1..4 and never displays or saves 0.
- [ ] **Flicker-free value stepping:** in an editor, each −/+ step (touch or physical) repaints only the value and hint regions — the row label, title, Back and −/OK/+ buttons do not flash. The Backlight live preview still changes the hardware duty on every step.
- [ ] **Control queue results are explicit:** applying Max conn, LED, Log level or Advertise logs `queued on BTC; NVS commit not confirmed` when `control_set_setting_field()` accepts the request. With allocation/queue fault injection, it logs `queue failed; setting not applied or committed`; neither case may print a committed/saved status without a completion record.
- [ ] **Power off** and **Restart** open a confirmation screen. **NO** (or **Back**) cancels; **YES** executes only after explicit confirmation. **BOOT short never triggers YES/OUI** and does not reset the confirmation idle timer. Restart aborts with a warning on checked-flush failure/busy/timeout; Power off continues with an explicit possible-data-loss warning.
- [ ] PWR short decrements through `3 -> 2 -> 1 -> off` when starting at 3; from factory default 1 it goes directly off. PWR wakes at visible level 1. No white/blank screen with an invisible active menu remains after off/wake.

### 4.5 Screensaver & Menu timeout
- [ ] **Screensaver** (off/10s/30s/60s/2min): while **connected and on battery**, each input resets the timer and the screen stays on; leaving it untouched turns the screen off to protect the battery. (Paused while USB is connected and while not connected.) While the screen is off, **two short taps wake it** (see 4.14); PLUS stays ignored.
- [ ] **Menu timeout = off:** open the menu and leave it — it never closes on its own.
- [ ] **Menu timeout = 10/30/60/120** (120 shown as `2min`): with the menu open, each touch/PLUS/PWR action or contextual BOOT OK **resets** the idle timer; BOOT elsewhere in the list/confirmation is inert and does not reset it. Stop interacting and after the chosen delay the log shows `UI: menu inactivity timeout, returning home` then `UI: menu close (inactivity timeout)`, and the menu returns **Home**.
- [ ] **Confirmation cancellation:** open **Power off**/**Restart** (confirmation screen), then let the menu timeout fire — the confirmation is cancelled and the menu returns Home (no power off/restart happens).
- [ ] **Backlight preview restore:** open **Backlight**, change the level (live preview), then let the menu timeout fire — the preview is cancelled and the saved level restored (`UI: backlight preview cancelled on menu close, restored=<s>`).
- [ ] **Persisted:** set **Menu timeout** to each of off/10/30/60/120, reboot, and confirm the boot log `NVS: ... menu_timeout=<value> ...` matches.

### 4.6 Auto lock (off/on, persisted, both wake paths)
- [ ] Requires the touch variant (no-op on the plain LCD). Default is **off** (`NVS: ... auto_lock=0 ...`).
- [ ] Set **Auto lock = on**: log `UI: auto lock=1 (queued)`; after commit/reboot the policy remains on.
- [ ] **Screensaver wake:** while **connected and on battery**, set **Screensaver = 10s** and stop interacting. After ~10s the log shows `UI: auto lock before sleep: screensaver` and the screen turns off. Press **PWR** to wake: the **lock screen** is shown directly (`render mode=4`), because the lock was applied just before the screen went off.
- [ ] **Ready deep-sleep wake:** on **battery** (USB unplugged) in **Ready**, leave the board untouched for 60s. The log shows `CLOCK: PWR wake enabled on GPIO5 (low)`, `CLOCK: Ready inactivity timeout, entering deep sleep`, and `UI: auto lock before sleep: ready-depth-sleep` (emitted in this order: the PWR wake source is armed first, before the lock and screen-off). Press **PWR** to wake: boot shows `UI: lock state at boot=1` and the **lock screen** remains.
- [ ] **Auto lock = off:** repeat both paths and confirm no lock is applied — wake returns to Home, not the lock screen.
- [ ] **Persisted:** reboot and confirm `NVS: ... auto_lock=1 ...` (or `0`) matches the last setting.
- [ ] Unlock with a continuous 2s hold (see 4.8).

### 4.7 Language (English/Francais, persisted, ASCII-only French)
- [ ] Default is **English** (`NVS: ... lang=0 ...`). Open **Language** and switch to **Francais**: log `UI: language=fr`; all menu labels switch to French.
- [ ] **ASCII-only French:** French screens use no accents — e.g. `Luminosite`, `Conn. max`, `Spin auto`, `Capture auto`, `Niveau log`, `Diffusion`, `Profil PGP`, `Couleur GUI`, `Langue`, `Veille`, `Delai menu`, `Verrou auto`, `Verrouillage`, `Eteindre`, `Redemarrer`, `Quitter`; title `REGLAGES`, **Back** = `Retour`, on/off = `oui`/`non`. No garbled or missing glyphs appear (the embedded font is ASCII-only).
- [ ] Switch back to **English**: log `UI: language=en`.
- [ ] In both languages and all 15 themes, verify the top-left title is always exactly `PokeCube`; bottom-center status changes between `Ready`/`Pret`, `Connecting`/`Connexion`, and `Connected`/`Connecte` without covering the title, connection count/countdown, or battery.
- [ ] **Persisted:** reboot and confirm `NVS: ... lang=1 ...` (French) or `lang=0` (English) matches; the menu and bottom status open in the persisted language. (Serial logs stay in English regardless.)

### 4.8 Manual screen lock (2s hold)
- [ ] Select **Lock screen**: `UI: screen locked; continuous touch for 2000 ms unlocks` and `render mode=4` appear. Short taps, PLUS, PWR, and BOOT shortcuts do not open the menu, change settings, or unlock the screen.
- [ ] **Icon stats row:** the top of the lock screen shows three equal columns with **icons instead of text labels** — a **Poké Ball** = caught, a **right/motion arrow** = the published fled counter, a **map pin** = stops — with the numeric value below each icon, matching the Home values. No overlap with the title, instructions, progress bar or hint.
- [ ] **Live update while locked:** while locked and connected, cause a stat change from the phone (catch a Pokémon / spin a stop): only the top stats band repaints — **no full-screen white flash** — and the new value appears; the title, instructions, progress bar/percentage and early-release hint stay stationary.
- [ ] **2 s timing and progress:** touch and release at about 1.5s: the log shows `UI: unlock hold cancelled at <n>%`, the regional progress bar returns to zero, and the screen stays locked. A fresh continuous hold of at least 2s (allow one 50 ms UI scheduling slot) shows `UI: screen unlocked` and returns Home without opening the menu. The instruction reads `Touch + hold 2 s` / `Maintenir 2 s`, and the lock log says `2000 ms`; progress is calculated from `UI_LOCK_HOLD_US=2000000`, not a separate hard-coded duration.
- [ ] **Wake cannot bypass the hold:** two-tap or PWR may light a locked panel, but neither starts `lock_touch_active`. After every wake, release and make a fresh continuous 2s touch; short taps and physical shortcuts still do not unlock.
- [ ] Lock again and let Ready deep sleep trigger: after PWR wake, `UI: lock state at boot=1` and the lock screen remain. PWR can wake but not unlock. Backlight on lock/sleep wake: a **nonzero** saved level is preserved; a saved level of **0** wakes at the default **level 1** and that default is then persisted to NVS. Intentional power off clears the retained lock.

### 4.9 Deep sleep & wake
- [ ] A finger held on the panel while waking the board does not generate a phantom tap.
- [ ] Leave the board untouched for 60s in Ready **on battery**: the log shows `CLOCK: PWR wake enabled on GPIO5 (low)` then `CLOCK: Ready inactivity timeout, entering deep sleep`, with no `esp_sleep_pd_config` assert. A short press on the middle PWR button (marker 9) wakes the board and the USB serial port re-enumerates. **Two-tap-to-wake cannot work here** (MCU asleep, GPIO48 not an RTC wake source) — PWR is required.

### 4.10 Touch calibration
- [ ] Touch calibration matches the display: top-left, top-right, bottom-left, and bottom-right taps report coordinates on the corresponding side. The conversion is `display_x = 239 - raw_y`, `display_y = raw_x`.

### 4.11 Battery
- [ ] **Active charge below 4.15 V:** with a partially discharged pack on USB, confirm `source=CHG_STAT`, `chg_stat=0`, `chg=1`, and `power=1`. `CHG` and the bolt are visible and Ready deep sleep is inhibited even at 3.8 V.
- [ ] **Full-scale versus termination:** once a level update is accepted at or above 4.00 V, the gauge reports 100% (the 100 mV hysteresis can hold the previous step briefly); it is acceptable for `chg=1` to remain set because the ETA6098 has not terminated yet. At hardware end-of-charge, confirm `chg_stat=1`, `chg=0`, and that `CHG`/the bolt disappears while 100% can remain. The percentage is a voltage estimate, not a coulomb counter.
- [ ] **Stepped gauge matches the vendor BSP:** with a fresh/accepted update at each point, verify 3500 mV = 1%, 3520 mV = 20%, 3640 mV = 40%, 3760 mV = 60%, 3880 mV = 80%, 3999 mV = 80%, and 4000 mV = 100%. The bar graph and BLE Battery Level use the same filtered value; 3.50 V must not appear as an optimistic ~50%.
- [ ] **Boundary hysteresis:** near 3.52/3.64/3.76/3.88/4.00 V, verify ±3 mV noise does not flap the percentage, gauge, BLE value, or redraw. A new step is accepted only after a 100 mV change from the last accepted sample; actual CHG_STAT indication is not delayed by this filter.
- [ ] **Power heuristic preserved:** with actual STAT idle, verify the combined power state still follows the old 4.15 V threshold (4149 mV off / 4150 mV on); with actual STAT active, verify power stays on below that threshold.
- [ ] **STAT-only overlay refresh:** above 4.15 V, toggle actual STAT while combined `power=1` remains unchanged (for example end-of-charge). The open settings overlay must refresh `CHG` within one 5 s sample even without a combined-power transition; the log must record both actual `chg` and combined `power` transitions.
- [ ] Battery icon shows a sane percentage and `LOW` disappears when the warning condition clears, without requiring a full-screen redraw. `BATT LOW` text uses the theme foreground on chrome themes and remains readable in every palette.
- [ ] While the percentage, gauge fill, CHG and LOW state are unchanged, ADC noise causes no visible battery repaint. A periodic regional update uses one 64-sample ADC reading, not separate tick+draw readings. USB plug/unplug changes only the bottom connection-count/countdown/battery regions; the fixed title, stats and center clock do not flash.
- [ ] **Physical charging check:** measure pack voltage over time or use a known-good USB power meter. Firmware has no current sensor and cannot prove physical current flow from STAT alone. If `source=voltage-fallback` appears, inspect the GPIO3 initialization error; if STAT says charging but pack voltage never rises, stop and check the supply/cable/connector/cell/charger instead of repeatedly flashing.

### 4.12 BLE pairing
- [ ] BLE pairing with Pokémon GO still works. On Android 16+, if pairing gets stuck, forget "Pokemon GO Plus" in the phone's Bluetooth settings (stale bond), then pair again.
- [ ] Virtual center button: emulated automatically (auto_button_task).

### 4.13 Themes (15 themes, NVS key `theme`)
- [ ] **Default is Pokédex on a missing key:** after a fresh flash/erase (no `theme` key in NVS), the boot log shows `NVS: ... theme=1` and the UI uses the Pokédex theme: red header/footer bars, pale blue gridded background, dark navy text, blue separators, and the drawn Master Ball with light contrast halo + red/yellow/green indicator trio beside the `PokeCube` title on the fixed Home/boot header (large drawn Poké Ball + title in the boot splash center).
- [ ] **Theme row has 15 values:** **Settings → Theme** (row 10, right after GUI color) cycles `Classic` / `Pokedex` / `GB R-B` / `GBC` / `DMG` / `Red` / `Blue` / `Yellow` / `Gold` / `Silver` / `Crystal` / `Ruby` / `Sapphire` / `Emerald` / `Platinum`; switching and pressing **OK** logs `UI: theme=classic|pokedex|gb-rb|gbc|dmg|red|blue|yellow|gold|silver|crystal|ruby|sapphire|emerald|platinum`, queues the per-key NVS save, and triggers exactly **one full redraw of the current layer**. Each layer uses the new colors when entered, and the Home title remains `PokeCube` in every theme.
- [ ] **GB Red-Blue visual check:** light DMG-green gridded screen, dark green text, red header/footer bars and selected rows, blue separators and unlock progress fill, white text on the red bars — on Home, list, editor, confirm, overlay, lock and boot splash.
- [ ] **GBC visual check:** dark indigo gridded screen, soft white text, purple header/footer bars and selected rows, gold separators and unlock progress fill.
- [ ] **DMG visual check:** the four-shade green approximation `#9BBC0F` `#8BAC0F` `#306230` `#0F380F` — the closest old Game Boy look; pale green text on the dark-green chrome bars.
- [ ] **Gen I visual check (Red / Blue / Yellow):** Red = soft red screen, muted red chrome, green secondary; Blue = ice-blue screen, pure blue chrome, red secondary; Yellow = pale yellow screen, yellow chrome with dark bar text, blue secondary.
- [ ] **Gen II visual check (Gold / Silver / Crystal):** Gold = pale blue screen, dark-gold chrome, red secondary, blue text; Silver = silver-gray screen, slate chrome, teal secondary; Crystal = yellow screen, brown chrome, blue-slate secondary.
- [ ] **Gen III visual check (Ruby / Sapphire / Emerald):** Ruby = soft red screen, red chrome, navy secondary; Sapphire = pale blue screen, blue chrome, navy text; Emerald = pale green screen, green chrome, brown secondary.
- [ ] **Platinum visual check:** dark charcoal gridded screen, gray chrome, lavender separators/secondary, white text — clearly distinct from the light themes and from GBC.
- [ ] **Classic palette is preserved:** in Classic the UI keeps the original white background + GUI-color foreground and no added chrome on every layer (Home, list, editor, confirm, overlay, lock). The fixed `PokeCube` title and separate bottom connection status are the intentional exceptions to the old top-status layout; no Ready/Connecting/Connected text overlaps the title.
- [ ] **Regional redraws stay theme/grid/bar correct:** in each chrome theme (all except Classic), scroll the menu, step an editor value, and watch the 1 Hz clock/stats: no white flashes and no stale pixels — regional fills use the theme background and restore the grid / bar zones. Regional redraw behavior is otherwise unchanged.
- [ ] **Zone-aware separators:** in a chrome theme, separators crossing the header/footer bars use the bar foreground (`on_accent`) while separators on the screen use the secondary accent (`accent2`); both stay readable.
- [ ] **GUI color still meaningful:** changing **GUI color** recolors the stat values and the session clock (secondary accents) in every theme; Classic keeps the exact legacy color, and on the dark themes (GBC, Platinum) the color is automatically lifted toward white and stays readable.
- [ ] **Backward compatible NVS (IDs 0..3):** a board flashed with an older firmware storing `theme=0` (Classic), `theme=1` (Pokedex), `theme=2` (GB Red-Blue) or `theme=3` (GBC) boots into that same theme — these IDs are frozen and never reordered.
- [ ] **NVS persistence at the new maximum:** set **Theme = Platinum (14)**, wait for the commit, reboot, and confirm `NVS: ... theme=14 ...` and the Platinum UI; repeat for at least one middle value (e.g. `theme=10` Crystal).
- [ ] **Rejection of invalid values:** on a controlled test NVS partition, store `theme=15` and separately a negative value (e.g. `-1`); reboot and verify both fall back to Pokedex (`theme=1`) with an explicit log line. A missing key also falls back to 1.
- [ ] **Persisted:** reboot and confirm `NVS: ... theme=<0..14> ...` matches the last setting.
- [ ] **Large stats never truncate:** with a stat value ≥ 10000, the value renders in the smaller font (all digits visible) on Home and on the lock screen instead of losing digits.

### 4.14 Two-tap-to-wake (touch variant)
- [ ] **Gesture:** with the LCD off but the MCU running (Screensaver timeout, or manual screen-off via the PWR backlight cycle / Backlight 0), two short taps wake the panel: each press **< 250 ms**, second press starting **≤ 400 ms after the first release**. Log: `TOUCH: two-tap wake gesture (locked=0)` then `UI: two-tap wake (locked=0)`.
- [ ] **First tap is inert:** a single short tap (or two taps outside the timing window) does nothing — no `UI_EVT_TOUCH`, Settings does not open, no control activates.
- [ ] **Saved backlight applies:** the wake goes through the same path as PWR — a nonzero saved level is preserved; a saved level of 0 wakes at the default level 1 and queues that level on every wake path. After commit/reboot, the boot log also reports level 1. BOOT remains inert while the screen is off and cannot substitute for the two-tap/PWR wake gestures.
- [ ] **No phantom input after any wake:** the wake taps never reach the UI; a real release plus a fresh press is required before touch works again. Repeat with a finger already held across initial boot and across PWR wake from Ready deep sleep: it must generate no down/up event, must not open Settings, and must not start the retained-lock 2 s hold until released and pressed fresh.
- [ ] **Lock is not bypassed:** with **Auto lock = on**, let the Screensaver lock+screen-off fire, then two-tap: the panel wakes on the **lock screen** (`render mode=4`, `UI: two-tap wake (locked=1)`) and the continuous **2 s hold is still required** to unlock. The wake taps do not start progress; release, then make a fresh 2 s hold.
- [ ] **PWR unchanged:** PWR short/long behave exactly as before in every state.
- [ ] **Deep-sleep limitation:** from **Ready inactivity deep sleep** two-tap does nothing (MCU asleep; touch INT GPIO48 is not an RTC wake source) — **PWR (GPIO5) is still required** there.

### 4.15 Empty PGP profile slots (P0–P5)
- [ ] **Boot fallback:** with the persisted NVS slot empty (e.g. slot with all-zero keys), the boot log shows `PGPEMU: profile P<n> has no keys; falling back to P<m>` and the device boots on the first configured slot; the top bar shows that `P<m>`. Reboot again: the fallback persisted, no repeated warning.
- [ ] **PWR ≥ 2.5 s cycle skips empty slots:** hold PWR at power-on; the log `GPIO: PWR held >= 2.5s at boot: profile <a> -> <b>` only ever lands on a configured slot, and the top bar matches.
- [ ] **Editor skips empty slots:** open **Settings → PGP profile**; stepping −/+ (touch or physical) only lands on configured slots — empty slots are never displayed as a selectable number. With a single configured slot, the value does not move.
- [ ] **Empty label:** if an empty slot is ever shown (e.g. no-keys boot), the value reads `Empty` (`Vide` in French), not a number.
- [ ] **Apply blocked:** pressing **OK** on an empty slot logs `UI: profile P<n> is empty; not applied` and does **not** reboot; the list still shows the active configured slot.
- [ ] **No configured slot at all:** with every slot empty, the boot log shows `PGPEMU: no configured PGP profile slot; advertising stays off` and `profile P<n> keys MISSING (advertising off)`; the Home screen keeps the fixed top-left **`PokeCube`** title and shows **`NO KEYS`** / `Add keys + reboot` only in the center; no `PGPEMU: advertising start successfully` appears and the board is not discoverable over BLE (no empty MAC advertised). The settings menu still opens.
- [ ] **No secrets in logs:** the serial log never contains key or MAC bytes (only slot numbers and loaded/MISSING state).
- [ ] **Recovery:** after adding real keys to `main/secrets.c` and reflashing, the boot log shows `keys loaded` and `advertising start successfully` returns.

### 4.16 UI persistence matrix (reboot audit)

| Value | Persistence class and location | Expected reload/result |
|---|---|---|
| Backlight | NVS `storage` / `backlight`, 0–3, factory default 1; migration marker `storage/ui_mig=1` | Persists after commit. Preview/`screen_on` are RAM-only. One time only, old default 3 migrates to 1; 0/1/2 and missing-key default 1 are preserved. After marker commit, later user level 3 is preserved. Every saved-0 → visible-1 wake queues level 1. |
| GUI color | NVS `storage` / `font_color`, 0–8, default 0 | Persists; invalid/missing values use 0. |
| PGP profile | NVS `storage` / `device`, 0–5, default 0 | Persists; existing empty-slot fallback still applies. Secrets/key material are not in this key. |
| Language | NVS `storage` / `lang`, 0=English, 1=Francais | Persists; invalid/missing values use English. Fixed title stays `PokeCube`. |
| Theme | NVS `storage` / `theme`, 0=Classic, 1=Pokedex, 2=GB Red-Blue, 3=GBC, 4=DMG, 5=Red, 6=Blue, 7=Yellow, 8=Gold, 9=Silver, 10=Crystal, 11=Ruby, 12=Sapphire, 13=Emerald, 14=Platinum | Persists; invalid/missing values (including 15 or negative) use Pokedex (1). IDs 0..3 are frozen for backward compatibility. |
| Screensaver policy | NVS `storage` / `screensaver`, exactly 0/10/30/60/120, default 30 | Persists; other values use 30. Remaining countdown is RAM-only. |
| Menu timeout policy | NVS `storage` / `menu_to`, exactly 0/10/30/60/120, default 30 | Persists; other values use 30. `menu_idle` is RAM-only. |
| Auto-lock policy | NVS `storage` / `auto_lock`, 0/1, default 0 | Persists independently of the actual lock bit. |
| Max conn / LED / log level / Advertise | Control module NVS `ctrl` / `settings` blob fields `max_connections`, `led_enabled`, `log_level`, `adv_enabled` | Module clamps and commits on BTC. Factory Max conn is 4 (range 1–4); valid existing NVS values are preserved. Log 1–3, booleans normalized. UI/advertising uses unique physical game+Companion links. Actual advertising/radio state is not the persisted desired flag. |
| Per-phone Autospin / Autocatch | Profile module NVS `pgp_dev`, per-BDA two-byte blob | Loaded on that phone's connection; missing records use frozen defaults. Commits on BTC; no active profile means no UI apply. |
| Session clock / Ready countdown | **RAM-only**: `minute`, `second`, `current_time` | Legacy NVS `minute`/`second` keys are ignored and never rewritten. Session starts at 60:00 on boot/a real Connected transition; Ready uses fixed 60 s. |
| Actual lock state and hold progress | **RTC-only lock magic/value** across deep sleep; progress RAM-only | Lock survives Ready deep sleep, not full power loss. Intentional power off clears it; missing touch clears it at boot. Auto-lock policy above still persists. Two-tap never bypasses the fresh 2 s hold. |
| Connection/menu/edit/confirm/backlight preview | **RAM-only session state** | Not reloaded. Back/timeout cancels preview; only OK applies it. |
| Session/lifetime stats | Home/Lock aggregate session totals are RAM-only and use the same active per-connection entries as Companion; lifetime totals remain in their per-BDA modules | Home/Lock sums every connected phone, removes each contribution on disconnect, and returns to zero when none remain or after reboot. `FLED` is the actual fled event, not legacy `seen - caught`. Legacy global counters are not assigned to a BDA. Revision-driven regional redraw does not itself persist stats. |

### 4.17 Persistence, fluidity, and power-boundary tests

- [ ] **Every UI-owned key:** set Backlight, GUI color, PGP profile, Language, Theme, Screensaver, Menu timeout and Auto lock to non-default values. Wait for the `NVS: committed seq=... keys=...` completion line, reboot, and verify both the boot `NVS:` summary and the actual screen/menu value. For Screensaver/Menu timeout test all five options, especially off=0 and 120=2min.
- [ ] **Immediate intentional restart:** repeat each UI-owned change and immediately choose **Settings → Restart** without waiting. Verify the order: BTC `lifetime_stats_flush_all_checked()` completes with a Boolean result published before the completion serial; only `true` is followed by the final UI-settings flush, `checked lifetime flush succeeded; restarting`, and reboot. Also request a companion/control `esp_restart()` immediately after a change to verify the registered UI-settings shutdown handler and the control module's own checked restart behavior.
- [ ] **Restart abort and profile rollback:** with fault injection, make the checked lifetime flush return false and separately prevent completion until the 1 s timeout. Both cases must log `restart aborted`, must not call `esp_restart()`, and must not print the success message. Retry after clearing the fault and verify restart then succeeds. During a PGP profile change, verify abort restores the prior RAM profile and menu, queues the old settings snapshot and advertising restart, and logs queue failure/radio-state-unconfirmed accurately if advertising restart cannot be queued. At session `00:00`, verify the log says a checked restart was requested—not that restart already happened—and that a later tick can retry after the fault clears.
- [ ] **Power/sleep barriers:** immediately after a change, test intentional Power off and Ready deep sleep, then wake/reboot and verify the value. With checked-flush failure and timeout injection, verify the explicit `safety power action continues; possible data loss of pending lifetime stats` warning and verify the power action still occurs. Do not deliberately overdischarge a LiPo to test battery cutoff; if that path must be exercised, use an approved current-limited bench-supply procedure.
- [ ] **Backlight preview semantics:** change the live preview and cancel with Back/PWR long/timeout; reboot and prove the old saved level remains. Press touch OK, PLUS long, and separately BOOT short; each must apply once, then reboot and prove the new level remains. Separately save level 0 and wake by PWR short, PWR long, two-tap and lock wake; each visible-level-1 result must be queued and reload as 1 after commit.
- [ ] **Missing/invalid values:** on a controlled test NVS partition (never on the only copy of provisioned data), remove each UI key and separately store out-of-range values, including a non-option Screensaver/Menu timeout such as 20, a theme value of 15, or a negative value. Verify the matrix defaults, then change one setting and verify only missing/invalid/changed keys are rewritten. Do not read or share secret key material while preparing this test.
- [ ] **One-time backlight migration:** only on a controlled test NVS partition, store `backlight=3` with no `ui_mig`; reboot and verify level 1 plus marker `ui_mig=1`. Set level 3 again, reboot twice, and verify it is never reset. Repeat with stored 0/1/2 (preserved) and with no backlight key (default 1, marker only). With fault injection, fail migration open/version-read/backlight-read/set/commit independently: no partial settings corruption or success log is allowed, and a later successful boot retries idempotently. Never perform this destructive setup on the only copy of provisioned data.
- [ ] **Legacy session keys:** in the same controlled NVS setup, preset stale `minute`/`second` values. Reboot: they must not appear or run the session clock. Connect and verify a real transition starts at 60:00; duplicate Connected events do not reset it. Watch at least 20 s and verify there is no 10 s UI NVS commit.
- [ ] **RTC versus NVS lock:** enable Auto lock and prove the policy survives a full power cycle. Prove the actual lock bit survives Ready deep sleep but clears on full power loss/intentional power off. On a buttons-only board, prove a retained lock is cleared at boot. In every locked wake case, two-tap/PWR wakes only the panel; a fresh continuous 2 s touch is still required. Hold a finger on the panel throughout boot/deep-sleep wake and verify the release-first gate prevents any unlock progress until that finger is released and pressed again.
- [ ] **Multi-phone session totals:** with two phones connected, trigger distinct caught/fled/spin events on each. Home and Lock must show the sum of both sessions; disconnect one and verify that only its contribution disappears; disconnect the last and verify all three values are zero. Reboot and verify zero again. Companion's per-phone session and persistent lifetime values must remain unchanged.
- [ ] **Module-owned settings:** with a missing control-settings blob verify factory Max conn 4; separately preserve a valid stored value 1 across upgrade. Reboot-test Max conn at 1 and 4 (and controlled invalid 0/5 clamps), LED, log level 1/3 and Advertise. Reconnect and reboot-test per-phone Autospin/Autocatch independently for two BDAs; verify one phone's values do not leak into the other's. These writes remain on BTC, not the LCD worker.
- [ ] **Failure behavior:** where fault injection is available, verify worker creation failure logs and uses the synchronous fallback, and NVS set/commit failure logs a warning with three deferred attempts rather than silently claiming success. Verify a false `lifetime_stats_flush_all_checked()` result travels with the completion serial and is not treated as success merely because the handler ran. A value that never commits remains RAM-only.
- [ ] **Sudden power boundary:** document, rather than “fix” by expectation, that immediate power removal/hardware reset/crash can lose the latest uncommitted deferred value and cannot run shutdown handlers. Intentional restart aborts on an unsuccessful checked lifetime flush; intentional power-off/deep-sleep continues with an explicit data-loss warning. Any NVS failure is still logged and can leave the value RAM-only.
- [ ] **SPI measurement — clock/stats:** with a logic analyzer on LCD CS=GPIO21, DC=GPIO45 and SCK=GPIO38, capture 10 s Connected idle. Verify no full 240×240 frame at 1 Hz, only fixed-width clock glyph writes; a stat revision touches only the numeric band (y=46..73). On Lock, a stat revision touches only y=0..59 and leaves icons/title/progress/hint intact.
- [ ] **SPI measurement — menu/branding:** capture same-page navigation, a page change, and a companion value publication. Same-page navigation touches only old/new rows; page change touches list+indicator; value publication touches only y=28..208. Title/chrome (y=0..27), separators and bottom buttons (y=212..239) produce no redraw transactions except real layer/theme/language/color transitions. Connection changes leave the fixed title untouched.
- [ ] **SPI/input measurement — latency and coalescing:** timestamp PLUS=GPIO4, PWR=GPIO5, contextual BOOT OK=GPIO0 or touch INT=GPIO48 against the first changed-region SPI transaction and compare with the pre-change firmware. Capture a real connection transition: the new path touches the 240×82 center plus independent bottom regions (24,600 pixels at 240×240 before independent stats/battery), not a 57,600-pixel full frame; duplicate state publications produce no SPI frame. If flash CS is accessible, also verify no periodic 10 s commit and that bursts coalesce to the latest snapshot.

## 5. Troubleshooting
- `assert failed` at boot on SPI => wrong port or wiring, check CS=21/DC=45/RST=40.
- Black screen => check backlight GPIO46 and PWR wake; if colors are wrong, validate the panel color order with a test pattern before changing `TFT_RGB_BGR`.
- Touch not detected => confirm the Touch variant, CST816S reset GPIO47, I2C GPIO41/42, address 0x15, and the boot log chip ID.
- Immediate deep sleep => inspect `BATTERY:` for actual `chg` and combined `power`, plus GPIO3/`CHG_STAT`; keep USB connected during UI tests only when power management reports active power (sleep/auto-lock tests need battery power). See [BATTERY.md](BATTERY.md).
- Screen off and a single tap does nothing => expected: use two short taps (<250 ms each, second within 400 ms of the first release) on the touch variant, or PWR. From Ready deep sleep only PWR works (GPIO48 is not an RTC wake source).
- Board wakes to a lock screen you cannot pass => hold one finger anywhere for 2s; if touch is unavailable the retained lock is cleared at boot. A full power cycle also clears it.
- Menu closed or screen turned off unexpectedly => that is the Menu timeout or Screensaver firing; set them to `off` while testing other features.
- BLE not advertising => check `CONFIG_BT_BLUEDROID_ENABLED=y` and `CONFIG_BT_BLE_42_FEATURES_SUPPORTED=y` in sdkconfig.
- Pairing stuck => forget the device on the phone (stale bond), keep USB plugged, retry.

## 6. Companion app (shortcuts/pgpemu)
- Flash, then open the companion app from [pgpemu.shrtcts.fr](https://pgpemu.shrtcts.fr/index.html) / [github.com/shortcuts/pgpemu](https://github.com/shortcuts/pgpemu). The board appears in the scan (control service UUID advertised in the scan response).
- Connect: the app runs GET_DEVICE_INFO / GET_GLOBAL_SETTINGS / GET_LED_STATE / GET_BATTERY / GET_CLIENT_SUMMARY / diagnostics (runtime stats, task list, client states as UTF-8 text).
- Settings (max connections 1..4, factory default 4, per-phone autospin/catch mode, LED, log level 1..3) persist in NVS across reboots; valid existing limits are preserved. New phone profiles default to autospin ON and catch ALL.
- Verify unique physical counting with Pokémon GO and Companion on one shared link (counted once), then a second phone/link (counted +1). Disconnect in both app-copy orders where controllable: the final count/state and advertising gate must be correct, with no stale mid-teardown snapshot or spurious Connected event.
- Verify four client-summary records, per-phone counters, known-device rename/forget, lifetime stats and event notifications; no secret key material appears in logs or control responses.
- The 5s settings overlay never covers the full menu or lock screen; it is discarded in both modes. While it is visible, change connection state and plug/unplug USB: its own BT and Batt/CHG rows must refresh rather than become stale. Hiding an already-hidden overlay must not force a Home repaint. BLE disconnect itself no longer performs a legacy UI NVS write.
- RESET_CLIENT_STATES returns BUSY while a game link is active. FORGET_PAIRINGS requires a successful indication, disconnects/drains all links, then clears BLE bonds and restarts; failed confirmation or a refused incoming link must leave pairings untouched.
