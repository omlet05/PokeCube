# PokéCube

![PokéCube logo](docs/assets/pokecube-logo.svg)

Pokémon GO Plus emulator for the **Waveshare ESP32-S3-Touch-LCD-1.54** (fork).

PokéCube is a DIY clone of the classic **Pokémon GO Plus** accessory, with **prewritten support for the Pokémon GO Plus + (`PGP+`)** matched automatically per profile slot. It uses an ESP32-S3 board's Bluetooth LE to talk to the Pokémon GO app on your phone, and its 1.54" 240x240 touch screen as a full on-device user interface: live statistics, a session clock, battery gauge, and a complete settings menu you can drive entirely with your finger.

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
| **10** | **BOOT** | **GPIO0** | Short press: **OK in the value editor only**; completely inert elsewhere. Hold + reset = bootloader/download mode. |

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
| PokeCube                                  P0      |  fixed title + PGP profile
+--------------------------------------------------+
|  CAUGHT        FLED        STOPS                 |  session statistics
|    12           3            45                  |
|                                                  |
|                     Ready                        |  center state text
|              Tap for settings                    |  hint (Ready state)
|                                                  |
|                                                  |
| 0/4 60s          Ready                [bat] 82%|  connections + countdown + state + battery
+--------------------------------------------------+
```

- **Top bar**: the fixed ASCII title **`PokeCube`** is always shown on the left in **all 15 themes**, in Ready/`Pret`, Connecting/`Connexion`, Connected/`Connecte`, and the no-keys state. Only Pokedex adds the drawn decor beside it: a small purple/white **Master Ball with a light contrast halo** on the left and a red/yellow/green indicator trio on the right. Ready/Pret and the other connection states are never drawn over this title. The active PGP profile (`P0`…`P5`) remains on the right.
- **Statistics**: three columns — CAUGHT, FLED (actual fled events), STOPS (items received) — show the **sum of all currently connected phone sessions**. Disconnecting a phone removes its session contribution; when the last phone disconnects or the device reboots, all three return to zero. Per-phone lifetime totals remain available in Companion. Values redraw only when the aggregate revision changes.
- **Session clock**: while **Connected**, a `MM:SS` session countdown appears in the center under a `SESSION` label (it starts at `60:00` on a real transition into Connected; when it reaches `00:00` the device requests a restart only after a checked lifetime flush succeeds; a failed/busy/timed-out flush aborts that attempt with a warning and a later tick can retry, and only a successful check is followed by the final UI-settings flush and restart). Duplicate Connected publications do not reset it. Ready and Connecting never show a stale clock. Each 1 Hz tick rewrites **only the five fixed-width glyph cells** of the digits (background + new pixels in one transaction) — there is no full-screen or central white erase flash and no periodic NVS write.
- **Bottom bar**: the left region shows **active/max unique physical BLE connections** across Pokémon GO and Companion. A phone using both GATT profiles on the same `conn_id` is counted **once**, while a separate Companion link adds one. At the factory default **Max conn = 4** this reads `0/4` (idle) or `1/4` (one physical phone); the boot splash can transiently show `0/4` before the first snapshot. **Lowering Max conn below the live count intentionally displays values such as `2/1`** (active links are not dropped). The count is followed by the Ready inactivity sleep countdown (`60s`…) or `USB` while charging when applicable — for example `1/4 60s` or `1/4 USB`; the **center region shows the connection state** (`Ready`/`Pret`, `Connecting`/`Connexion`, or `Connected`/`Connecte`) without touching the logo/title; the right region contains the battery percentage and icon, with `CHG`/a bolt while the ETA6098 actively charges, a voltage-gauge 100% threshold at 4.00 V (with 100 mV update hysteresis), or a `LOW` warning below 3.50 V (see [docs/BATTERY.md](docs/BATTERY.md)). These regions redraw independently. Disconnect publication and the advertising gate run after Control/game teardown so a shared link cannot leave a stale count. If a theme/font cannot fit the optional suffix, only the countdown/`USB` suffix is omitted so the active/max count remains readable.

The diagram shows the **Classic** theme. In the default **Pokedex** theme the same layout gains a red header bar (carrying a drawn Master Ball + a red/yellow/green indicator trio + the same fixed `PokeCube` title on the left) and a red footer bar, a pale blue gridded background, navy text and blue separators — see **Themes** in §4. Stat values of five digits and up fall back to the smaller font instead of truncating.

**Tap anywhere on the Home screen to open Settings.**

---

## 4. The Settings list

The Settings menu has **18 rows**, shown **6 at a time** (30 px rows, 29 px fill) with a page indicator and touch scroll buttons:

```
+--------------------------------------------------+
| SETTINGS                              1-6/18     |
+--------------------------------------------------+
| Backlight                                    1   |
| Max conn                                     4   |
| LED                                          on  |
| Autospin                                     off |
| Autocatch                                    off |
| Log level                                    2   |
|                                                  |
|     [   ^   ]   [   Back   ]   [   v   ]         |
+--------------------------------------------------+
  ^ / v scroll through all 18 rows.
  One tap on a row directly opens its editor or action.
  Back exits to Home. The title and empty space are inert.
```

**One tap on a row directly opens its editor or action** — there is no select-then-confirm-two-taps sequence. Navigation back is via **explicit Back buttons only** (the drawn `Back` rectangles); large invisible touch strips are deliberately not used, because they caused accidental exits.

**Flicker-free (regional) navigation**: moving the selection repaints **only the old and new 30 px rows (29 px fill)**; when the visible page changes, **only the list region and the small page indicator** are redrawn — the title, separator and `^ / Back / v` buttons keep their pixels. A settings publication from the companion app or BTC repaints **only the list value rows**, and coalesces with a simultaneous page/selection change instead of repainting static chrome. Ordinary touch/button activity resets idle timers but does not itself request a full frame. Full repaints are reserved for real layer transitions (open/close, list ↔ editor ↔ confirm) and whole-layer changes such as language, theme or color, so scrolling through the 18 rows never scintillates.

### The 18 rows, in order

| # | Row | Kind | Values | Default | Notes |
|---|-----|------|--------|---------|-------|
| 1 | **Backlight** | value | 0–3 (0 = screen off) | 1 | Live preview; OK saves, Back restores; one-time upgrade migrates old default 3 → 1 (see §5/§8) |
| 2 | **Max conn** | value | 1–4 | 4 | Maximum unique physical BLE links; valid existing NVS values are preserved |
| 3 | **LED** | value | on / off | on | GO Plus LED |
| 4 | **Autospin** | value | on / off | on | Auto-spin PokéStops for the active phone profile |
| 5 | **Autocatch** | value | off / all / new only | all | Auto-catch mode for the active phone profile |
| 6 | **Log level** | value | 1–3 | 2 | 1 = debug, 2 = info, 3 = verbose |
| 7 | **Advertise** | value | on / off | on | BLE advertising |
| 8 | **PGP profile** | value | 0–5 | 0 | Secrets slot; changing it reboots the device. **Empty slots (no keys) are skipped** in the editor and can never be applied — see §10 |
| 9 | **GUI color** | value | 9 colors | 0 | Accent color of the UI; secondary accent (stat values, session clock) in the non-Classic themes |
| 10 | **Theme** | value | 15 themes: Classic / Pokedex / GB R-B / GBC / DMG / Red / Blue / Yellow / Gold / Silver / Crystal / Ruby / Sapphire / Emerald / Platinum | Pokedex | Persisted in NVS (`theme`, 0–14); one full redraw on change (see below) |
| 11 | **Language** | value | English / Francais | English | Persisted in NVS (see §8) |
| 12 | **Screensaver** | value | off / 10s / 30s / 60s / 2min | 30s | Inactivity screen-off while connected |
| 13 | **Menu timeout** | value | off / 10s / 30s / 60s / 2min | 30s | See below |
| 14 | **Auto lock** | value | on / off | off | Lock on sleep so wake is locked (see §7) |
| 15 | **Lock screen** | action | — | — | Locks immediately; `n/a` without touch panel |
| 16 | **Power off** | action | — | — | Asks for confirmation |
| 17 | **Restart** | action | — | — | Asks for confirmation |
| 18 | **Exit** | action | — | — | Closes the menu, back to Home |

All value rows wrap around at both ends of their range. Settings are **persisted in NVS** once committed; UI-owned changes use a coalescing writer. Intentional restart is gated by the checked lifetime flush and aborts on failure/timeout, while power-off/deep-sleep attempts the flush and continues its safety action with a warning. See the complete persistence matrix and power-loss boundary in §8.

### Menu timeout

**Menu timeout** (default **30 s**, choices **off / 10s / 30s / 60s / 2min**) is a safety net: if the menu is left untouched, the firmware **returns to Home and safely cancels whatever was in progress** — an open editor (a Backlight live preview is reverted to the saved level) or a pending Power off / Restart confirmation. Touch, PLUS/PWR activity, or a contextual **BOOT OK** resets the timer, so active use keeps the menu open indefinitely; BOOT is completely inert outside the editor and does not reset timers there. Setting it to `off` disables the timeout.

### Themes (15 choices)

**Settings → Theme** selects the visual theme among **15** choices: **Pokedex** (the default when the NVS `theme` key is missing or invalid, e.g. after a fresh flash or erase), **Classic**, **GB R-B** (short menu label for **GB Red-Blue**), **GBC**, **DMG**, **Red**, **Blue**, **Yellow**, **Gold**, **Silver**, **Crystal**, **Ruby**, **Sapphire**, **Emerald** and **Platinum**. The choice is persisted in NVS (`theme`, values **0–14**; IDs **0–3 are frozen** for backward compatibility and must never be reordered — new themes are only appended). Changing it queues the per-key save and triggers **one full redraw** of the current layer — every layer is repainted in the new colors as it is entered, while the fixed `PokeCube` Home title remains present in all 15.

> These are **original, era/device-inspired interpretations, not exact reproductions of game interfaces**. All graphics (chrome bars, grid, icons, the Master Ball/indicators, the Poké Ball) are **local TFT primitives — no copyrighted image assets** are used. See [docs/THEMES.md](docs/THEMES.md) for the full palette reference and research sources.

| ID | Label | Era / inspiration | Distinguishing colors |
|----|-------|-------------------|------------------------|
| 0 | Classic | Original pre-theme UI | White background, GUI-color text, no chrome |
| 1 | Pokedex (default) | Kanto/Johto Pokédex device | Red chrome, pale blue screen `#DCEEF2`, navy text, blue secondary accents |
| 2 | GB R-B | Game Boy DMG + Pokémon Red/Blue hybrid | DMG-green screen `#9BBC0F`, red chrome, blue secondary |
| 3 | GBC | Game Boy Color boot screen | Dark indigo `#241C44`, purple chrome, gold secondary (dark theme) |
| 4 | DMG | Original Game Boy | Four-shade green `#9BBC0F` `#8BAC0F` `#306230` `#0F380F` |
| 5 | Red | Gen I — Pokémon Red | Soft red screen, muted red chrome, green secondary |
| 6 | Blue | Gen I — Pokémon Blue | Ice-blue screen, pure blue chrome, red secondary |
| 7 | Yellow | Gen I — Pokémon Yellow | Pale yellow screen, yellow chrome (dark bar text), blue secondary |
| 8 | Gold | Gen II — Pokémon Gold | Pale blue screen, dark-gold chrome, red secondary, blue text |
| 9 | Silver | Gen II — Pokémon Silver | Silver-gray screen, slate chrome, teal secondary |
| 10 | Crystal | Gen II — Pokémon Crystal | Yellow screen `#FFFF84`, brown chrome, blue-slate secondary |
| 11 | Ruby | Gen III — Pokémon Ruby | Soft red screen, red chrome, navy secondary |
| 12 | Sapphire | Gen III — Pokémon Sapphire | Pale blue screen, blue chrome, navy text |
| 13 | Emerald | Gen III — Pokémon Emerald | Pale green screen, green chrome, brown secondary |
| 14 | Platinum | Gen IV databox | Dark charcoal `#20242B`, gray chrome, lavender secondary (dark theme) |

- **Pokedex** (default): signature **red header/footer bars**, a **pale blue** screen with a **subtle 16 px grid**, **dark navy** text, and **blue** secondary accents (on-screen separators, the unlock progress fill). The fixed Home/boot header carries a **locally drawn Master Ball** (purple upper half, symmetric white `M`, light lower half and a light halo that keeps it visible on the red bar) on the left and a **red/yellow/green indicator trio** on the right, plus the ASCII **`PokeCube`** title. The boot splash keeps its **large drawn Poké Ball** in the center; the lock screen keeps its live icon stats and themed footer without the Home header decor. All are TFT primitives only — no external or copyrighted image assets.
- **GB Red-Blue**: a **Game Boy DMG / Pokémon Red-Blue** retro hybrid — a **light DMG green** gridded screen with **dark green** text, **red** header/footer bars and selected rows, and **blue** secondary accents (separators, unlock progress). White text on the red bars keeps everything readable.
- **GBC**: a **Game Boy Color boot-screen** interpretation — a **dark indigo** gridded screen with **soft white** text, **purple** header/footer bars and selected rows, and **gold** secondary accents.
- **DMG**: the **four-shade green approximation `#9BBC0F` `#8BAC0F` `#306230` `#0F380F`** — the closest look to the original old Game Boy. (DMG has no canonical hex; this is a widely used community approximation.)
- **Red / Blue / Yellow**: **Gen I** interpretations. **Gold / Silver / Crystal**: **Gen II**. **Ruby / Sapphire / Emerald**: **Gen III**. **Platinum**: a **dark Gen IV databox** interpretation — together with GBC it is one of the **two dark themes**.
- **Classic**: the original white background with the GUI-color foreground and no added chrome. Its palette is preserved; the fixed `PokeCube` title and independent bottom connection status are the intentional branding/layout exceptions to the old top-status text.
- The theme applies consistently to **Home, the Settings list/editor/confirmation, the companion-app overlay, the lock screen and the boot splash**. Every regional (dirty) redraw fills with the **active theme background/foreground** (bar-aware, grid-restoring), so no white flashes or stale pixels appear in any theme; regional redraw behavior itself is unchanged.
- **Zone-aware separators**: on chrome bars they use the bar foreground (`on_accent`); on the screen they use the secondary accent (`accent2`), keeping both zones readable.
- **GUI color stays meaningful**: it colors the secondary accents — the live stat values on Home and the lock screen and the session clock — while text and chrome use the theme palette. Classic keeps the exact legacy color; every other theme preserves the hue but mixes it **toward black or white only as needed** for readable contrast (toward white on the dark GBC and Platinum themes).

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
|          BOOT=OK  PWR long=Back                  |
+--------------------------------------------------+
```

**Backlight is special: it previews live.** Every − / + press (touch or physical button) changes the actual backlight duty immediately so you can see the result, but **nothing is saved yet**:

- **OK** — by touch, **PLUS long**, or **BOOT short** — queues the new level for its per-key NVS commit and returns to the list; the log says `commit not confirmed` until the writer's completion record exists. Restart flushes it only after the checked lifetime flush succeeds; power-off/deep-sleep paths attempt the flush but continue their safety action with a warning on failure.
- **Back** (or PWR long, or the menu timeout) **restores the previously saved level** — the preview is simply discarded.
- Level **0** (screen off) keeps the **last visible preview** on screen until you press **OK**, so the editor can never disappear before you confirm; OK then really turns the screen off.

Other value rows show the hint `OK = save` and apply only on OK. **BOOT short (< 1.2 s)** is an additional OK input only while this editor is visible: it never opens a list row, never presses YES/OUI on Power off/Restart confirmations, and is completely inert on Home, in the list, on the lock screen, and while the screen is off. **BOOT long is inert**; hold BOOT during reset when bootloader mode is intended.

Stepping a value with **− / +** (touch or physical buttons) repaints **only the value and hint regions** of the editor — the row label, title, Back and −/OK/+ buttons are not redrawn, so value scrolling is flicker-free as well. The Backlight **live preview** still applies to the hardware duty on every step; only the screen repaint is regional.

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
- **YES / Restart** first waits for the BTC checked lifetime flush. Queue failure, an already-pending flush, an NVS failure, or timeout **aborts the restart** with a clear warning and returns to the list; only success is followed by the final UI-settings flush and `esp_restart()`.
- **YES / Power off** still releases the battery latch for safety even if the checked lifetime flush fails or times out, but logs an explicit possible-loss warning for pending lifetime stats.

**Lock screen** and **Exit** act immediately, with no confirmation.

---

## 7. The Lock screen

Select **Settings → Lock screen** to block accidental input (pocket, bag…):

```
+--------------------------------------------------+
|    (O)          ->           (p)                 |  icons, no text labels
|     12           3             45                |  caught / fled / stops (live)
+--------------------------------------------------+
|                  SCREEN LOCKED                   |
|                                                  |
|                 Touch + hold 2 s                 |
|                anywhere to unlock                |
|                                                  |
|             [#############-------------]         |
|                     42%                          |
|                                                  |
|              Release early to cancel             |
+--------------------------------------------------+
```

- **Live stats on the lock screen**: the top row shows the **same aggregate session values as Home** — **caught**, **fled** (actual fled events) and **pokestops** — summed across every connected phone, in three equal columns, using **language-neutral icons instead of text labels**: a **Poké Ball** `(O)` = caught, a **right/motion arrow** `->` = fled, a **map pin** `(p)` = stops. The numeric value sits below each icon. Every full lock redraw includes the icons.
- **Live update while locked**: when a stat changes while the screen is locked (and connected), only the **top stats band** (the icon/value row above the separator) is repainted — the title, instructions, progress bar and hint keep their pixels, so there is **no full-screen white flash**.
- **Unlocking requires one continuous 2-second touch anywhere on the screen.** A progress bar and percentage fill while you hold; **releasing early cancels and resets the bar**. A short tap does nothing.
- While locked, normal touch actions and the PLUS/PWR/BOOT shortcuts are ignored. PWR can only wake the panel; holding it ≥ 4 s still powers off safely. On a lock wake, a **nonzero saved backlight level is preserved**, while a **saved level of 0 wakes at the visible default 1 and persists it** (you cannot wake to an invisible level-0 backlight).
- The lock is **retained in RTC memory across Ready deep sleep**, so it is still active after wake. An intentional **Power off clears it**.
- **Every boot/deep-sleep wake requires an observed finger release before touch input is accepted.** A finger already held across the wake cannot open the UI or start the 2 s unlock hold; release it, then make a fresh continuous press.
- This is an accidental-input lock, **not an authentication boundary**.
- On a board **without a working touch panel**, the row shows `n/a` and any retained lock is cleared at boot, so the device can never become unusable.

### Auto lock

**Auto lock** (default **off**) automates this: when enabled, the firmware locks the screen **just before any sleep** — both the Screensaver timeout and the Ready inactivity deep sleep — so that **waking the device lands on the lock screen** instead of an unprotected Home screen. Unlock with the same continuous 2 s hold.

---

## 8. Language and UI persistence

### Language

**Settings → Language** offers **English / Francais** (default **English**), persisted in **NVS** (`lang`) so it survives reboots. The fixed Home title remains the ASCII `PokeCube` in both languages; bottom status uses `Ready`/`Pret`, `Connecting`/`Connexion`, and `Connected`/`Connecte`.

- The embedded fonts are **ASCII-only**, so French device text intentionally avoids accents (`Luminosite`, `Veille`, `Eteindre`, `Verrouillage`…).
- **Serial logs always remain in English**, whatever the UI language, to keep diagnostics unambiguous.

### Persistence matrix

| Value | Persistent representation | Reload, validation, and write behavior |
|---|---|---|
| **Backlight level** | NVS namespace `storage`, key `backlight`; 0–3, factory default 1 | Missing/invalid values fall back to 1. Before the first settings read, a one-time migration writes marker `storage/ui_mig=1`: an existing old-default value 3 becomes 1 once, values 0/1/2 are preserved, and a missing backlight key keeps default 1 while only the marker is written. After a successful marker commit, later user choices — including 3 — are never reset. Normal changes use the deferred UI writer. The editor preview and `screen_on` are RAM-only; every exceptional saved-level 0 → visible-level 1 wake (PWR, two-tap, or lock) queues level 1. |
| **GUI color** | `storage` / `font_color`; 0–8 with the current nine-color table, default 0 | Missing/out-of-range values fall back to 0; changes use the deferred UI writer. |
| **PGP profile slot** | `storage` / `device`; 0–5, default 0 | Invalid values fall back to 0, then the existing empty-slot safety selects the first configured slot if needed. Boot fallback and boot-time PWR slot changes write synchronously. A menu slot change restarts only after the checked lifetime flush and final UI write; on abort it restores the prior RAM profile/menu and queues the old snapshot and advertising restart, without claiming those queued actions completed. Key material itself is not stored in this UI key. |
| **Language** | `storage` / `lang`; 0=English, 1=Francais | Missing/invalid values fall back to English; changes use the deferred UI writer. |
| **Theme** | `storage` / `theme`; 0=Classic, 1=Pokedex, 2=GB Red-Blue, 3=GBC, 4=DMG, 5=Red, 6=Blue, 7=Yellow, 8=Gold, 9=Silver, 10=Crystal, 11=Ruby, 12=Sapphire, 13=Emerald, 14=Platinum | Missing/invalid values (including 15 or negative) fall back to Pokedex (1); all 15 valid values reload unchanged. IDs 0–3 are frozen for backward compatibility; new themes are appended only. |
| **Screensaver policy** | `storage` / `screensaver`; exactly 0, 10, 30, 60, or 120 seconds, default 30 | Non-option values fall back to 30 rather than being truncated or used as an arbitrary timeout. The remaining countdown (`screensaver`) is RAM-only. |
| **Menu timeout policy** | `storage` / `menu_to`; the same five options, default 30 | Non-option values fall back to 30. The idle counter (`menu_idle`) is RAM-only. |
| **Auto-lock policy** | `storage` / `auto_lock`; 0=off, 1=on, default off | Missing/invalid values fall back to off. This policy is distinct from the actual locked bit below. |
| **Max connections, LED, log level, Advertise** | Control-module NVS namespace `ctrl`, blob `settings` fields `max_connections`, `led_enabled`, `log_level`, `adv_enabled` | Factory Max conn is **4**; a valid existing NVS value remains authoritative and is not overwritten by the new default. The control module validates/clamps its frozen ranges and commits on the BTC workqueue, not in the LCD render/input task. The UI/advertising gate counts unique physical game+Companion links. Advertise is desired policy; actual radio state is RAM/BTC state. |
| **Per-phone Autospin and Autocatch** | Profile-module namespace `pgp_dev`, per-BDA key, two-byte settings blob | Loaded lazily when that phone profile connects; missing records use the frozen defaults (Autospin on, Autocatch all), and invalid catch modes use the default. Setters commit on BTC. No active phone profile means the UI cannot apply these rows. |
| **Session clock and Ready countdown** | **Intentionally RAM-only** (`minute`, `second`, `current_time`) | Legacy NVS keys `minute` and `second` are ignored and no longer written. The session starts at 60:00 on boot/a real Connected transition; Ready uses the fixed 60 s `waiting_time`. Duplicate Connected events do not reset the session. |
| **Actual screen-lock state** | **Intentionally RTC-only**, `RTC_NOINIT_ATTR` magic + value; not an NVS setting | Retained across Ready deep sleep/wake, cleared by intentional power off or full power loss, and cleared at boot if touch is unavailable. Auto-lock **policy** persists separately in NVS. The 2 s hold progress is RAM-only. |
| **Connection/menu/edit/confirm state and backlight preview** | **Intentionally RAM-only** | These are session/UI state, not settings to reload. Only OK applies an edited value; Back/timeout discards a backlight preview. |
| **Session and lifetime statistics** | Home/Lock session totals are RAM-only and sum every active phone's entry in the same stats table used by Companion; per-BDA lifetime totals remain in their own modules | Home/Lock removes a phone's contribution on disconnect and returns to zero when no phone remains or after reboot. `FLED` is the actual fled event, not the legacy `seen - caught` estimate. Legacy global counter keys are not mapped to a phone BDA. Stat revisions dirty only the numeric regions. UI restart/sleep waits on BTC use `lifetime_stats_flush_all_checked()` and publish its Boolean result with the existing completion serial, so “ran” is not treated as “NVS succeeded.” |

### Commit barriers and power-loss boundary

- At boot, `ui_migrate_defaults_once()` first performs the one-time backlight `3 → 1` migration and commits marker `ui_mig=1`; then `nvs_read()` applies defaults, validates every UI-owned key, and records which stored values are valid. A missing or invalid key is repaired individually on the next write; valid unchanged keys are not rewritten. The duplicate second `nvs_flash_init()` was removed.
- Normal UI-owned changes capture the latest snapshot and overwrite a **one-entry queue** in a low-priority worker. A 75 ms coalescing delay collapses bursts; the worker writes **only missing, invalid, or changed keys**, calls `nvs_commit()` whenever it sets any key, logs one concise `NVS: committed seq=<n> keys=0x<mask>` line per successful actual commit, and uses up to three total attempts on failure. A mutex plus sequence numbers prevents an older worker item from overwriting a newer synchronous flush. Render/input tasks do not wait for flash. If worker creation fails, the logged fallback is synchronous so a setting is not silently dropped.
- **UI restart is checked and abortable.** The BTC handler calls `lifetime_stats_flush_all_checked()` and stores its Boolean result before publishing the existing completion serial. The UI waits up to 1 s; queue failure, an already-pending request, a false checked result, or timeout aborts `esp_restart()` with a warning. Only success runs the final `nvs_write()` and restart. A profile-change abort restores the previous RAM profile/menu and queues the old settings snapshot and advertising restart; those queued actions are not claimed committed or active.
- **Sleep/power actions remain safety-critical.** Power off, Ready deep sleep, and battery cutoff wait up to 100 ms for the same checked result. Failure/timeout logs an explicit possible-data-loss warning and the power action continues. `esp_register_shutdown_handler(nvs_write)` covers only UI-owned settings on `esp_restart()`; it is not a lifetime-flush completion channel. Deep sleep does not invoke restart handlers, so its explicit checked wait remains necessary.
- Control/profile module settings keep their own BTC-serialized commits; they were not moved into the LCD worker. `menu_apply` now checks `control_set_setting_field()`: successful queuing logs `queued on BTC; NVS commit not confirmed`, while allocation/queue failure logs `queue failed; setting not applied or committed`. A later module-side NVS failure can still leave the RAM value applied, so the UI does not claim a committed status without a completion path.
- **Boundary:** sudden power removal, a hardware reset button, or a crash cannot run a deferred commit or shutdown handler. The most recent uncommitted change can therefore be lost; wait for the worker during external-reset tests. Intentional restart aborts on an unsuccessful checked lifetime flush; intentional power-off/deep-sleep continues with a data-loss warning. RTC lock retention is deliberately deep-sleep-only, not power-cycle persistence.

### Measurable redraw and I/O reductions

- The connected 1 Hz path no longer performs the old whole-settings NVS commit every 10 s and no longer copies/sums the stats snapshot a second time; stats are revision-driven.
- A periodic battery update previously sampled the 64-sample ADC in the tick and again in `draw_battery()` (128 samples). Regional updates now reuse one sample (64), and ADC noise that cannot change percent, gauge fill, CHG, or LOW does not repaint at all. USB plug/unplug dirties only countdown/battery regions.
- A real Home connection transition repaints the 240×82 center band and the independent bottom countdown/connection regions instead of a 240×240 frame; at 240×240 those state regions total 24,600 pixels before any independent stats/battery update. Duplicate connection publications do nothing. The fixed title, profile, labels, and chrome stay untouched.
- Menu value publications now repaint the 240×180 list region rather than the full frame, and coalesce with page/selection changes. Existing old/new-row, editor-value, lock-stat, lock-progress, grid, and bar restoration paths remain intact. Activity alone no longer sets `refresh_screen`.
- BLE disconnect no longer performs a legacy UI NVS write. The companion overlay still redraws when its own BT/battery values or layer change (including connection and USB transitions), while a hide request for an already-hidden overlay no longer forces a Home repaint.

---

## 9. Navigation flow

```
                              tap anywhere / PLUS short
                    +----------------------------------+
                    |                                  |
                    v                                  |
+---------+   tap a row   +-----------+   tap value row   +----------+
|  HOME   |-------------->| SETTINGS  |------------------>|  EDITOR  |
|         |               | 18 rows   |                   | -  OK  + |
+---------+               +-----------+                   +----------+
     ^                         |  ^                             |
     |                         |  |                             |  OK / BOOT = save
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
     |                    +---------------+   continuous 2 s hold   +---------+
     |                    |  LOCK SCREEN  |------------------------>|  HOME   |
     |                    | (O)  ->  (p)  |      anywhere           +---------+
     |                    |  12   3   45  |   (release early=cancel)
     |                    | [#####---] 42%|
     |                    +---------------+
     |                          |
     +--------------------------+-------------------------------------------+
           any Back / Exit / menu timeout returns here, safely
```
Lock-screen icons: `(O)` = caught (Poké Ball), `->` = fled (motion arrow), `(p)` = stops (map pin) — live values, see §7.

PLUS/PWR work in parallel everywhere; BOOT is deliberately contextual:

| Input | In the list | While editing | On confirmation |
|---|---|---|---|
| **PLUS short** | next row | value +1 (wraps) | — |
| **PLUS long (≥1.2 s)** | open editor / run action | confirm & save (OK) | YES (confirm) |
| **BOOT short (<1.2 s)** | — (inert) | confirm & save (OK) | — (never YES) |
| **PWR short** | previous row | value −1 (wraps) | Back (cancel) |
| **PWR long (≥1.2 s)** | exit menu | Back (cancel) | Back (cancel) |
| **PWR ≥ 4 s** | power off (always works) | power off | power off |

BOOT long is inert. Outside the value editor, BOOT short is also inert and does not reset activity timers. Holding BOOT during reset still enters the ROM bootloader; GPIO0 is configured after boot with pull-up only, separately from PLUS/PWR.

---

## 10. Getting your keys (SUOTA, high level)

The firmware needs the device key and blob of a real Pokémon GO Plus, extracted with **Suota Go+**:

- Ready-to-install APK for **Android 17 (API 37)**: [Suota-Go-Plus-Modern releases](https://github.com/omlet05/Suota-Go-Plus-Modern/releases) (source included as the `suota-go-plus-modern` submodule; fork of [Jesus805/Suota-Go-Plus](https://github.com/Jesus805/Suota-Go-Plus), migrated to .NET MAUI).
- Firmware `.img` files and the extracted keys JSON go to `Android/data/com.coderjesus.suota_pgp/files/SuotaPgp/` on the phone.
- If you get an error at step 10, pair the device manually, then it works.
- Copy the extracted keys into `main/secrets.c` (never commit it — see the warning in §2).

These steps use the companion app and the **original** GO Plus firmware only; the PokéCube firmware itself and the SUOTA code are unchanged by this port's UI work.

### Empty PGP profile slots (P0–P5)

`main/secrets.c` can hold up to **six** key slots (P0–P5), selected with `set_device(slot)`. Each slot is **automatically matched to its device model** at boot (`pgp_slots_scan()`):

- **Classic Pokémon GO Plus (`PGP`)**: configured when `MAC`, `DEVICE_KEY`, and `BLOB` contain non-zero bytes.
- **Pokémon GO Plus + (`PGP+`, prewritten)**: configured when `MAC`, `PGP_PP_CERT` (`PGP_PP_CERT_LEN > 0`), and `PGP_PP_PRIV_KEY` contain non-zero bytes (see [docs/PGP-PLUS-PLUS.md](docs/PGP-PLUS-PLUS.md) and the commented template in `main/secrets.c.example`).
- **Empty slot**: an all-zero slot is skipped during profile selection and never advertised.

Values are only compared against zero — **no key material or MAC is ever logged**:

- **Boot fallback**: if the persisted NVS slot is empty (or out of range), the firmware automatically falls back to the **first configured slot** and persists it, so it never boots into an empty slot.
- **PWR ≥ 2.5 s cycle**: skips empty slots (same detection as before, now shared with the menu).
- **Settings → PGP profile editor**: −/+ navigation **skips empty slots** (they are never selectable), an empty slot would be labelled `Empty`/`Vide`, and **applying an empty slot is blocked** — no reboot into an empty profile is possible.
- **No configured slot at all**: the firmware keeps the UI running but shows an explicit **`NO KEYS`** screen and **never starts BLE advertising** (and never programs a base MAC from an empty slot), so an empty MAC is never emitted over the air. Add keys to `main/secrets.c` and reboot to recover.

> Detection limit: a *partially* filled slot (e.g. MAC present but key all-zero) is treated as not configured only when a field is entirely zero; authoritative per-field validation would require an interface provided by `secrets.c` itself (e.g. `bool secrets_slot_configured(uint8_t slot)`), which is intentionally not modified here.

---

## 11. Sleep, wake, and power

- **Power on (battery)**: press **PWR** once. The firmware latches `BAT_EN` (GPIO2) HIGH at boot, so the board keeps running on the LiPo when USB is unplugged.
- **PWR short press**: decrements the backlight one level (`3 → 2 → 1 → 0 (off)` when starting at 3); from the factory default 1, the first short press turns the screen off. Pressing while off wakes at visible level 1. The level is persisted in NVS. Level 0 is a real off state — no invisible touch targets.
- **PWR long (≥ 1.2 s)**: toggles the screen on/off immediately (in the menu it works as **Back**).
- **PWR ≥ 4 s**: powers the board off by releasing the battery latch (on USB the board stays powered).
- **Hold PWR ≥ 2.5 s while powering on**: switch to the next configured **PGP profile** (empty slots are skipped; a short press to power on does *not* switch profile). Independently of this gesture, the boot itself already **falls back to the first configured slot** when the persisted one is empty (see §10).
- **Ready inactivity deep sleep**: on battery, after **60 s** in the Ready state without input, the board deep-sleeps (the countdown shows in the bottom bar). Accepted touch/PLUS/PWR activity resets it; BOOT counts only when validating an editor OK and is inert on Home. **Connecting is sleep-proof** during pairing, and **actual USB charging (or the preserved high-voltage power heuristic) keeps the device awake**.
- **Wake**: a short PWR press wakes the board through `ext0` on GPIO5. If wake setup ever fails, the firmware stays awake rather than entering an unrecoverable sleep.
- **Screensaver**: while connected, the screen turns off after the configured inactivity time (default 30 s). While the screen is off, **PLUS and BOOT are ignored** and touch only listens for the **two-tap-to-wake** gesture (below); a finger held during wake-up is never turned into a phantom tap.
- **Two-tap-to-wake** (touch variant only): when the LCD is off but the MCU is still running — **Screensaver** timeout or a **manual screen-off** (PWR backlight cycle / Backlight 0) — the firmware keeps polling the CST816S and wakes the panel on **two short taps**: each press must be **< 250 ms**, and the second press must start **≤ 400 ms after the first release**. The **first tap does nothing** (it never opens Settings or activates a control); the wake fires on the **second release** and goes through the same `ui_screen_on()` path as PWR, so the **saved backlight level** applies (a saved level of 0 wakes at the visible default 1). After the wake, a **real release followed by a fresh press** is required before any touch input is accepted (phantom suppression), so the wake taps themselves never reach the UI. **While screen-locked** (manual or auto lock), two-tap may light the panel on the lock screen but **never bypasses the continuous 2 s unlock hold**. **PWR behavior is unchanged.**
- **Deep-sleep limitation**: the **Ready inactivity deep sleep** cannot use two-tap-to-wake — the MCU is asleep and the touch INT line (**GPIO48**) is **not an RTC wake source**, so **PWR (GPIO5) is still required** to wake from deep sleep. Two-tap only works for screen-off states where the MCU keeps running.
- **Battery safety**: the onboard ETA6098 charger handles CC/CV and 4.2 V termination in hardware. `CHG`/the bolt follow its real `CHG_STAT` signal on GPIO3; the percentage uses the official Waveshare BSP's stepped voltage estimate and 100 mV update hysteresis, with a 100% threshold at 4.00 V and no boundary flapping, so it can show 100% before charge termination once an update is accepted. Firmware adds a `LOW` warning below **3.50 V**, and if the cell stays below **3.25 V** while not charging, the board shows `BATT LOW` for 2 s, then cuts the battery latch to protect the cell. See [docs/BATTERY.md](docs/BATTERY.md) for the signal meanings, logs, and hardware verification steps.

---

## 12. Companion app

This port implements the **control GATT service** of the [pgpemu](https://pgpemu.shrtcts.fr/index.html) project ([shortcuts/pgpemu](https://github.com/shortcuts/pgpemu)), so its Android companion app can connect and manage the device. It supports up to **four simultaneous phone profiles**, per-phone autospin/catch settings, session and lifetime counters, known-device rename/forget, event notifications, device info, battery, runtime stats, LED state, advertising control, log level and restart. The service UUID `bbe87709-5b89-4433-ab7f-8b8eef0d8e40` is advertised in the scan response so the app can find the device. Settings are persisted in NVS; secret device keys are never returned by the control service or written to logs. When a setting is changed from the app, a small overlay appears on screen for 5 s (suppressed while the **full menu** or the **lock screen** is open).

**Connection counting:** the Home counter and advertising gate use unique physical links across the game and Companion GATT profiles, not the sum of both profile memberships. A shared `conn_id` counts once; a separate Companion phone/link adds one. Factory **Max conn = 4** stops new advertising at four unique links, while valid existing NVS limits remain unchanged. Disconnect snapshots, connection-state events and radio re-evaluation are finalized after Control/game teardown, including either GATT app-copy order, to prevent stale counts or spurious Connected events.

**Safety behavior:** `RESET_CLIENT_STATES` is rejected with `BUSY` while a game link is active. `FORGET_PAIRINGS` first requires a successful response indication, then disconnects and drains every link before erasing pairings and restarting; a failed confirmation or a newly refused link leaves the pairings untouched. OTA/provisioning and crash-report decoding are not implemented by this port.

---

## 13. Troubleshooting

| Symptom | What to do |
|---|---|
| Board not visible in Bluetooth after a power cycle | Check the boot log: `profile P<n> keys loaded` means a configured slot is active; `keys MISSING (advertising off)` means **no slot has keys** — advertising is intentionally off and the screen shows `NO KEYS`. Add keys to `main/secrets.c` and reboot. If a slot is empty, the boot already fell back to the first configured one (`profile P<n> has no keys; falling back to P<m>`), and the PGP profile editor cannot select empty slots. |
| Pairing stuck ("pairing in progress" in Pokémon GO) | Forget "Pokemon GO Plus" in the phone's Bluetooth settings (a stale bond blocks re-pairing on Android 16+), then pair again. |
| Screen is off and a single tap does nothing | That is normal: a single tap never wakes the panel. Use **two short taps** (< 250 ms each, second within 400 ms of the first release) on the touch variant, or press **PWR**. From **Ready deep sleep** only **PWR** works (GPIO48 is not an RTC wake source). A finger held during wake-up is ignored to prevent phantom actions. |
| Locked and a tap does not unlock | Keep **one finger down continuously for 2 s** anywhere; watch the progress bar. Releasing early resets it. |
| Backlight preview "stuck" after leaving the editor | It is not saved: Back, PWR long, or the menu timeout all restore the saved level. Only **OK** (touch, PLUS long, or BOOT short in the editor) queues the new level; wait for the NVS completion record to confirm commitment. |
| Menu keeps closing on its own | That is the **Menu timeout** (default 30 s). Raise it or set it to `off` in Settings. |
| Lock screen row shows `n/a` | The board has no working touch panel (plain LCD-1.54); use the physical buttons. Any retained lock is cleared at boot on such boards. |
| Battery drains fast / device sleeps mid-session | Ready deep sleep after 60 s is by design on battery; use USB charging to stay awake, and note Connecting never sleeps. |
| `CHG` is missing or 100% never appears | Check the `BATTERY:` log for `chg_stat`, `chg`, `power`, and `source`. `CHG` follows GPIO3/`CHG_STAT`, while 100% is the 4.00 V gauge threshold and can appear before charging terminates. See [docs/BATTERY.md](docs/BATTERY.md); do not repeatedly flash if pack voltage is not rising. |
| First flash fails or behaves oddly | The partition table changed (1.5 MB / 0x177000 app): run `idf.py -p <PORT> erase_flash` once, then flash again. |

See [docs/TEST-ESP32S3-LCD-1.54.md](docs/TEST-ESP32S3-LCD-1.54.md) for the hardware test checklist.

---

## 14. Project links

- Go Plus emulator: https://github.com/yohanes/pgpemu
- Architecture overview: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- Pokémon GO Plus + guide: [docs/PGP-PLUS-PLUS.md](docs/PGP-PLUS-PLUS.md)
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
| Charger status (ETA6098 `CHG_STAT`, active low, internal pull-up) | GPIO3 |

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

## Support

If you'd like to support this project:

[![ko-fi](https://www.ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/omlet05)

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
