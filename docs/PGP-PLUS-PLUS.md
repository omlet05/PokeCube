# Pokémon GO Plus + (`PGP+`) Support Guide

PokéCube includes **prewritten support** for the **Pokémon GO Plus +** (`PGP+`) alongside the classic **Pokémon GO Plus** (`PGP`). Model matching is automatic per profile slot (`P0–P5`) and per BLE connection.

> **Status:** Prewritten and PC unit-tested (`test_pgp_plus_plus`), awaiting a real **Pokémon GO Plus +** dump to fill in your device credentials and verify the `TODO(PGP+_DUMP)` UUIDs/payloads against a live device.

---

## 1. What you need to dump from a real GO Plus +

Unlike the classic 2016 GO Plus (which uses a 16-byte `DEVICE_KEY` + 256-byte `BLOB` with AES-128), the **Pokémon GO Plus +** uses an **nRF52 SoC + external SPI flash** and authenticates with a **Nintendo-signed certificate** and **ECDSA P-256** signature.

To pair with the Pokémon GO app, you need:

1. **Bluetooth MAC Address** (`MAC[6]`)
2. **Device Certificate** (`PGP_PP_CERT`, up to `PGP_PP_CERT_MAX_LEN = 512` bytes, plus `PGP_PP_CERT_LEN`)
3. **ECDSA P-256 Private Key** (`PGP_PP_PRIV_KEY[32]`)
4. *(Optional)* **Device/Session Key** (`PGP_PP_DEVICE_KEY[16]`, if required by your dump's key derivation)

> **Never commit `main/secrets.c`.** Keep your dumped certificate, private key, and MAC private, and do not run the clone and the original hardware simultaneously on the same account.

---

## 2. Configuring a `PGP+` slot in `main/secrets.c`

Open `main/secrets.c` (copied from [main/secrets.c.example](file:///home/omlet/Projects/PokeCube/main/secrets.c.example)) and configure any slot `0–5` with your dumped `PGP+` material:

```c
} else if (device == 1) {
    uint8_t mac[6] = { 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF };
    static const uint8_t pp_cert[] = {
        /* dumped certificate bytes */
    };
    static const uint8_t pp_priv_key[32] = {
        /* dumped 32-byte ECDSA P-256 private key */
    };

    for (int i = 0; i < 6; i++) MAC[i] = mac[i];
    DEVICE_MODEL = PGP_MODEL_PLUS_PLUS;
    memcpy(PGP_PP_CERT, pp_cert, sizeof(pp_cert));
    PGP_PP_CERT_LEN = sizeof(pp_cert);
    memcpy(PGP_PP_PRIV_KEY, pp_priv_key, sizeof(pp_priv_key));
}
```

You can mix Classic `PGP` slots and `PGP+` slots in the same `main/secrets.c`. At boot, `pgp_slots_scan()` probes every slot and automatically classifies each one as `PGP`, `PGP+`, or `NONE` (empty).

---

## 3. Verifying `TODO(PGP+_DUMP)` constants before flashing

Before building for your dumped device, check the `TODO(PGP+_DUMP)` markers in [main/pgp_plus_plus.c](file:///home/omlet/Projects/PokeCube/main/pgp_plus_plus.c) against your SPI flash dump or a BLE packet capture (`nRF Connect` / Wireshark):

| Item | Location | What to verify |
|---|---|---|
| **Advertising payload** | `s_pp_raw_adv_data` | Local name `"Pokemon GO Plus +"` and the trailing service/manufacturer AD bytes |
| **GATT Service & Char UUIDs** | `GATTS_SERVICE_UUID_PLUS_PLUS`, `GATTS_CHAR_UUID_PP_*` | 128-bit UUIDs for `CENTRAL_TO_SFIDA`, `SFIDA_COMMANDS`, `SFIDA_TO_CENTRAL`, `LED`, `BUTTON`, `BALL_TYPE`, and `SLEEP_SYNC` |
| **Handshake framing** | `pgp_pp_start_handshake()`, `pgp_pp_process_handshake_write()` | Exact command/status header bytes and whether the central's challenge is hashed with SHA-256 before ECDSA P-256 signing |
| **Button / Ball-throw payload** | `pgp_pp_send_button_press()` | Exact notification bytes for Poké (`PGP_PP_BALL_POKE`), Great (`PGP_PP_BALL_GREAT`), and Ultra (`PGP_PP_BALL_ULTRA`) ball throws |

---

## 4. How model matching works at runtime

1. **Boot & Profile Selection**: `pgp_load_slot(slot)` clears all Classic and `PGP+` credential buffers, calls `set_device(slot)`, and runs `secrets_detect_active_model()` to set `pgp_active_model` and `DEVICE_MODEL`.
2. **BLE Advertising**: `ESP_GATTS_REG_EVT` advertises `"Pokemon GO Plus"` for `PGP_MODEL_CLASSIC` or `"Pokemon GO Plus +"` for `PGP_MODEL_PLUS_PLUS`.
3. **Connection & GATT Dispatch**: `pgp_handshake_slot_t.model` records the active model on connect.
   - `PGP+` GATT writes/reads route to `pgp_pp_handle_write()` / `pgp_pp_send_cert_read()`, while `PGP+` LED notifications reuse `handle_led_notify_from_app()` (so autospin, autocatch, session counters, and Companion events work identically).
   - Mismatched writes (e.g. Classic writes while in `PGP+` mode, or vice versa) are rejected with `ESP_GATT_AUTH_FAIL`.
   - Auto-button presses dispatch to `pgp_pp_send_button_press()` when `state->model == PGP_MODEL_PLUS_PLUS`.

See [docs/ARCHITECTURE.md](file:///home/omlet/Projects/PokeCube/docs/ARCHITECTURE.md) for the full module and task architecture.
