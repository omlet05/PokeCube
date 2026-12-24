# PokéCube UI, Settings & Persistence Guide

## 1. The Home screen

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

- **Top bar**: Fixed ASCII title `PokeCube` on the left in all 15 themes (`Pokedex` adds a drawn Master Ball + red/yellow/green indicator trio). Active PGP profile (`P0`…`P5`) sits on the right.
- **Statistics**: `CAUGHT`, `FLED` (actual fled events), and `STOPS` show the **sum of all currently connected phone sessions**. Disconnecting a phone removes its contribution; rebooting resets to zero. Five-digit+ values fall back to a smaller font.
- **Session clock**: While **Connected**, a `MM:SS` countdown starts at `60:00` under `SESSION` (redrawn 1 Hz per digit cell, no full-screen flash). At `00:00`, the device requests a restart only after a checked lifetime flush succeeds.
- **Bottom bar**: Left shows `active/max` unique physical BLE links across Pokémon GO and Companion (e.g. `0/4` idle, `1/4` connected; lowering Max conn below live count shows e.g. `2/1` without dropping links), followed by Ready sleep countdown (`60s`…) or `USB`. Center shows connection state (`Ready`/`Pret`, `Connecting`/`Connexion`, `Connected`/`Connecte`). Right shows battery %, `CHG`/bolt, or `LOW` (< 3.50 V).

**Tap anywhere on the Home screen to open Settings.**

---

## 2. The Settings list (18 rows)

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
```

One tap on a row directly opens its editor or action. Navigation back uses explicit `Back` buttons only. Regional redraws repaint only changed rows/values so scrolling never flickers.

| # | Row | Kind | Values | Default | Notes |
|---|---|---|---|---|---|
| 1 | **Backlight** | value | 0–3 (0 = off) | 1 | Live preview; OK saves, Back restores |
| 2 | **Max conn** | value | 1–4 | 4 | Max unique physical BLE links |
| 3 | **LED** | value | on / off | on | GO Plus LED |
| 4 | **Autospin** | value | on / off | on | Auto-spin PokéStops for active phone |
| 5 | **Autocatch** | value | off / all / new only | all | Auto-catch mode for active phone |
| 6 | **Log level** | value | 1–3 | 2 | 1 = debug, 2 = info, 3 = verbose |
| 7 | **Advertise** | value | on / off | on | BLE advertising |
| 8 | **PGP profile** | value | 0–5 | 0 | Secrets slot; changing reboots (empty slots skipped) |
| 9 | **GUI color** | value | 9 colors | 0 | Secondary accent (stat values, session clock) |
| 10 | **Theme** | value | 15 themes | Pokedex | Persisted in NVS (`theme`, 0–14). See [THEMES.md](THEMES.md) |
| 11 | **Language** | value | English / Francais | English | Persisted in NVS (`lang`); serial logs stay English |
| 12 | **Screensaver** | value | off / 10s / 30s / 60s / 2min | 30s | Inactivity screen-off while connected |
| 13 | **Menu timeout** | value | off / 10s / 30s / 60s / 2min | 30s | Returns to Home and cancels pending edits/confirms |
| 14 | **Auto lock** | value | on / off | off | Lock on sleep so wake lands on lock screen |
| 15 | **Lock screen** | action | — | — | Locks immediately (`n/a` without touch panel) |
| 16 | **Power off** | action | — | — | Asks for confirmation |
| 17 | **Restart** | action | — | — | Asks for confirmation |
| 18 | **Exit** | action | — | — | Closes menu, back to Home |

---

## 3. Value editor & confirmations

- **Value editor (`-` / `OK` / `+` + `Back`)**:
  - **Backlight** previews live on every `-`/`+` step; **OK** (touch, **PLUS long**, or **BOOT short**) queues the NVS commit, while **Back** (or **PWR long** / menu timeout) restores the saved level. Level `0` keeps the last visible preview until **OK**.
  - **BOOT short (< 1.2 s)** acts as **OK** only inside the value editor (inert everywhere else; BOOT long is inert).
- **Confirmations (`NO` / `YES`)**:
  - **Restart** waits for the BTC checked lifetime flush (`lifetime_stats_flush_all_checked()`); failure/timeout aborts the restart with a warning.
  - **Power off** attempts the checked flush, logs a warning on failure/timeout, and releases the battery latch for safety.

---

## 4. The Lock screen

- Displays live aggregate `CAUGHT` `(O)`, `FLED` `->`, and `STOPS` `(p)` counts with language-neutral icons (only the top stats band repaints on updates).
- **Unlock**: continuous **2-second touch** anywhere on the screen (releasing early cancels).
- **Wake**: a nonzero saved backlight level is preserved; saved level `0` wakes at `1` and persists it. Retained in RTC memory across Ready deep sleep; cleared by Power off or when touch is unavailable. Every wake requires an observed finger release before touch input is accepted.

---

## 5. Navigation flow & physical buttons

```
HOME --(tap / PLUS short)--> SETTINGS (18 rows) --(tap value)--> EDITOR (- OK +)
  ^                              |    ^                                |
  |                         Back |    | Exit / timeout                 | OK=save / Back=cancel
  |                              v    |                                v
  |                          CONFIRM (NO -> SETTINGS, YES -> Power off / Restart)
  |                              |
  +------------------------------+--- LOCK SCREEN (2s hold -> HOME)
```

| Input | In the list | While editing | On confirmation |
|---|---|---|---|
| **PLUS short** | next row | value +1 (wraps) | — |
| **PLUS long (≥1.2 s)** | open editor / run action | confirm & save (OK) | YES (confirm) |
| **BOOT short (<1.2 s)** | — (inert) | confirm & save (OK) | — (never YES) |
| **PWR short** | previous row | value −1 (wraps) | Back (cancel) |
| **PWR long (≥1.2 s)** | exit menu | Back (cancel) | Back (cancel) |
| **PWR ≥ 4 s** | power off (always works) | power off | power off |

---

## 6. NVS persistence & commit barriers

- **UI settings (`storage` namespace)**: `backlight` (one-time `3 → 1` migration via `ui_mig=1`), `font_color`, `device` (PGP slot `0–5`), `lang`, `theme` (`0–14`), `screensaver`, `menu_to`, `auto_lock`. Normal UI edits use a 75 ms coalescing low-priority `nvs_worker` that writes only changed/missing/invalid keys.
- **Control & per-phone settings**: `ctrl/settings` (`max_connections`, `led_enabled`, `log_level`, `adv_enabled`) and `pgp_dev/<BDA>` (`autospin`, `catch_mode`) commit on the BTC workqueue.
- **RAM/RTC-only state**: Session clock, Ready countdown, menu/editor state, and backlight preview are RAM-only; the active screen-lock bit is RTC-only (`RTC_NOINIT_ATTR`).
