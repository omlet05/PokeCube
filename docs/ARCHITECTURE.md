# PokéCube Architecture

PokéCube is an ESP32-S3 firmware (ESP-IDF v5.x, Bluedroid GATTS/GAP) for the **Waveshare ESP32-S3-Touch-LCD-1.54** that emulates official Pokémon GO accessories with an on-device 240x240 touch UI, NVS persistence, and a Companion BLE control service.

---

## 1. High-Level Module Map

| Module | Responsibility |
|---|---|
| [main/pgpemu.c](file:///home/omlet/Projects/PokeCube/main/pgpemu.c), [main/pgpemu.h](file:///home/omlet/Projects/PokeCube/main/pgpemu.h) | Main application, Bluedroid GAP/GATTS lifecycle, UI loop (`main_task`), slot probing, button/LED automation, sleep & battery management |
| [main/pgp-cert.c](file:///home/omlet/Projects/PokeCube/main/pgp-cert.c), [main/aes.c](file:///home/omlet/Projects/PokeCube/main/aes.c) | Classic **Pokémon GO Plus** AES-128-CTR / AES-hash challenge-response (`generate_chal_0`, `generate_next_chal`, `generate_reconnect_response`) |
| [main/pgp_plus_plus.c](file:///home/omlet/Projects/PokeCube/main/pgp_plus_plus.c), [main/pgp_plus_plus.h](file:///home/omlet/Projects/PokeCube/main/pgp_plus_plus.h) | **Pokémon GO Plus +** (`PGP+`) GATT service (`gatt_db_plus_plus`), ECDSA P-256 (`mbedtls`) + certificate handshake, advertising payloads, ball-type selection |
| [main/secrets.h](file:///home/omlet/Projects/PokeCube/main/secrets.h), [main/secrets.c.example](file:///home/omlet/Projects/PokeCube/main/secrets.c.example) | Per-slot (`P0..P5`) credential provisioning (`main/secrets.c`, git-ignored) and active model detection |
| [main/control.c](file:///home/omlet/Projects/PokeCube/main/control.c), [main/control.h](file:///home/omlet/Projects/PokeCube/main/control.h) | Companion BLE GATT control service (`0x40..0x43` on `bbe87709-5b89-4433-ab7f-8b8eef0d8e40`) |
| [main/profiles.c](file:///home/omlet/Projects/PokeCube/main/profiles.c), [main/profile_types.h](file:///home/omlet/Projects/PokeCube/main/profile_types.h) | Frozen per-connection profile state (`PGP_MAX_SLOTS = 4`), session stats, settings |
| [main/known_devices.c](file:///home/omlet/Projects/PokeCube/main/known_devices.c), [main/stats.c](file:///home/omlet/Projects/PokeCube/main/stats.c), [main/lifetime_stats.c](file:///home/omlet/Projects/PokeCube/main/lifetime_stats.c) | Bonded phone tracking (`PGP_KNOWN_DEVICES_MAX = 15`), per-phone and lifetime NVS stats |
| [main/touch.c](file:///home/omlet/Projects/PokeCube/main/touch.c), [components/tft](file:///home/omlet/Projects/PokeCube/components/tft) | CST816S I2C capacitive touch driver and ST7789 SPI 240x240 display driver |

---

## 2. Dual-Model Architecture & Model Matching

PokéCube supports both the **classic Pokémon GO Plus** (`PGP_MODEL_CLASSIC`) and the **Pokémon GO Plus +** (`PGP_MODEL_PLUS_PLUS`), matching behavior automatically to the active profile slot and pairing connection.

### 2.1 Boot-Time Slot Probing
At boot (`pgp_slots_scan()` in `main/pgpemu.c`):
1. Each slot `0..5` is cleared and loaded via `pgp_load_slot(slot)` -> `set_device(slot)`.
2. `secrets_detect_active_model()` inspects the populated buffers (never logging key material):
   - **`PGP_MODEL_PLUS_PLUS`**: `MAC` is non-zero and `pgp_pp_credentials_configured(MAC)` is true (`PGP_PP_CERT_LEN > 0`, non-zero `PGP_PP_CERT` and `PGP_PP_PRIV_KEY`).
   - **`PGP_MODEL_CLASSIC`**: `MAC`, `DEVICE_KEY`, and `BLOB` are all non-zero.
   - **`PGP_MODEL_UNKNOWN`**: Slot is empty/unconfigured (skipped by profile switching; blocks BLE advertising if all slots are empty).
3. `pgp_active_model` and `DEVICE_MODEL` are set to the active slot's detected model.

### 2.2 Dynamic BLE Identity
During `ESP_GATTS_REG_EVT`:
- **`PGP_MODEL_CLASSIC`** advertises as `"Pokemon GO Plus"` with `raw_adv_data` / `raw_scan_rsp_data`.
- **`PGP_MODEL_PLUS_PLUS`** advertises as `"Pokemon GO Plus +"` with `pgp_pp_get_raw_adv_data()` / `pgp_pp_get_raw_scan_rsp_data()`.

Both Classic and Plus+ GATT attribute tables (`gatt_db_battery`, `gatt_db_led_button`, `gatt_db_certificate`, and `gatt_db_plus_plus`) are registered in the GATT server.

### 2.3 Per-Connection Model Matching & Dispatch
Each active connection slot (`pgp_handshake_slot_t`) captures `state->model = pgp_active_model` on `ESP_GATTS_CONNECT_EVT`:
- **Classic writes/reads** (`certificate_handle_table`, `led_button_handle_table`) require `state->model == PGP_MODEL_CLASSIC` and run the AES-128-CTR/hash handshake (`handle_protocol()`).
- **Plus+ writes/reads** (`plus_plus_handle_table`) require `state->model == PGP_MODEL_PLUS_PLUS`:
  - `IDX_CHAR_PP_CENTRAL_TO_SFIDA_VAL` / `_CFG` / `_SFIDA_TO_CENTRAL_VAL`: routed to `pgp_pp_handle_write()` / `pgp_pp_send_cert_read()` (ECDSA P-256 signing + certificate chain).
  - `IDX_CHAR_PP_LED_VAL`: routed to the shared `handle_led_notify_from_app()` so autospin, autocatch, session counters, and Companion events work identically for both models.
  - `IDX_CHAR_PP_BALL_TYPE_VAL`: selects Poké / Great / Ultra Ball (`pgp_pp_ball_type_t`).
- **Button notifications (`pgp_button_send_btc`)**: dispatches to `led_button_handle_table[IDX_CHAR_BUTTON_VAL]` for `PGP_MODEL_CLASSIC` or `pgp_pp_send_button_press()` (`plus_plus_handle_table[IDX_CHAR_PP_BUTTON_VAL]`) for `PGP_MODEL_PLUS_PLUS`.

---

## 3. Task & Concurrency Model

- **BTC Task (Bluedroid callbacks)**: Owns GAP/GATTS state, `pgp_handshake_slots`, and advertising gating (`pgp_start_advertising` / `pgp_stop_advertising`). UI/button tasks serialize work onto BTC via `pgp_post_btc()`.
- **`main_task`**: Owns the TFT display, menu state, touch/button UI events (`ui_event_queue`), and sleep/screensaver timers.
- **`auto_button_task`**: Receives queued button-press requests (`button_queue`) from LED pattern detection and dispatches them to BTC via `pgp_post_btc(pgp_button_send_btc, ...)`.
- **`nvs_worker`**: Coalesces UI/settings NVS writes off the UI and BLE paths.
