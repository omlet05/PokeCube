#ifndef CONTROL_H
#define CONTROL_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_gatts_api.h"
#include "profile_types.h" /* frozen shared API (phase 0); declares control_emit_game_event() */

// Companion app control service (compatible with shortcuts/pgpemu companion app)
// Service bbe87709-5b89-4433-ab7f-8b8eef0d8e40
//   command  ...41 (write)    request  = [opcode][payload]
//   response ...42 (indicate) response = [status][opcode][payload]
//   event    ...43 (notify)   event    = [seq][type][slot]
//
// Phase A: the wire protocol is migrated to the frozen profile_types.h API and
// to the reference semantics of /tmp/pgpemu-ref/pgp_control.c, using
// /tmp/pgpemu-ref/control_vectors.txt as the oracle. See
// tmp/compat-owner-plan.md (ownership plan) and tmp/compat-wire-issues.md
// (open integration issues).
//
// Attribution for adapted reference definitions (BSD-2-Clause, full text in
// main/profile_types.h and /tmp/pgpemu-ref/LICENSE):
// Copyright (c) 2018, Yohanes Nugroho
// Copyright (c) 2023, spezifisch <spezifisch23@proton.me>
// Copyright (c) 2025, shortcuts <me@shortcuts.codes>
// All rights reserved.

// Opcode registry — this file stays the single registry (plan §4.2); values
// match /tmp/pgpemu-ref/control_vectors.txt.
#define CONTROL_OP_HELP                 0x01
#define CONTROL_OP_GET_GLOBAL_SETTINGS  0x02
#define CONTROL_OP_SAVE_SETTINGS        0x03
#define CONTROL_OP_RESTART              0x06
#define CONTROL_OP_GET_LED_STATE        0x07
#define CONTROL_OP_CYCLE_LOG_LEVEL      0x08
#define CONTROL_OP_GET_RUNTIME_STATS    0x09
#define CONTROL_OP_GET_TASK_LIST        0x0A
#define CONTROL_OP_ADVERTISE_START      0x0B
#define CONTROL_OP_ADVERTISE_STOP       0x0C
#define CONTROL_OP_GET_CLIENT_STATES    0x0D
#define CONTROL_OP_RESET_CLIENT_STATES  0x0E
#define CONTROL_OP_SET_MAX_CONNECTIONS  0x0F
#define CONTROL_OP_TOGGLE_AUTOSPIN      0x10
#define CONTROL_OP_TOGGLE_AUTOCATCH     0x11
#define CONTROL_OP_GET_CLIENT_SUMMARY   0x12
#define CONTROL_OP_GET_DEVICE_INFO      0x13
#define CONTROL_OP_SET_AUTOSPIN         0x14
#define CONTROL_OP_SET_AUTOCATCH        0x15
#define CONTROL_OP_SET_LOG_LEVEL        0x16
#define CONTROL_OP_FORGET_PAIRINGS      0x18
#define CONTROL_OP_LIST_KNOWN_DEVICES   0x1D
#define CONTROL_OP_RENAME_KNOWN_DEVICE  0x1E
#define CONTROL_OP_FORGET_KNOWN_DEVICE  0x1F
#define CONTROL_OP_GET_LIFETIME_STATS   0x20
#define CONTROL_OP_RESET_LIFETIME_STATS 0x21
#define CONTROL_OP_GET_CRASH_REPORT     0x22
#define CONTROL_OP_CLEAR_CRASH_REPORT   0x23
#define CONTROL_OP_SET_CATCH_MODE       0x24
#define CONTROL_OP_SET_LED_ENABLED      0x25
#define CONTROL_OP_GET_BATTERY          0x26
#define CONTROL_OP_PROVISION_SECRETS    0x17
#define CONTROL_OP_OTA_BEGIN            0x19
#define CONTROL_OP_OTA_DATA             0x1A
#define CONTROL_OP_OTA_END              0x1B
#define CONTROL_OP_OTA_ABORT            0x1C

// Status codes. Wire values are frozen in profile_types.h (pgp_status_t).
// These legacy macros keep their exact names per the legacy-global freeze
// rule; control.c static-asserts they equal the PGP_STATUS_* equivalents and
// uses the PGP_STATUS_* names for all new code (plan §4.1).
#define CONTROL_STATUS_OK                 0x00 /* PGP_STATUS_OK */
#define CONTROL_STATUS_ERR_UNKNOWN_OPCODE 0x01 /* PGP_STATUS_ERR_UNKNOWN_OPCODE */
#define CONTROL_STATUS_ERR_MALFORMED      0x02 /* PGP_STATUS_ERR_MALFORMED_PAYLOAD */
#define CONTROL_STATUS_ERR_MALFORMED_PAYLOAD CONTROL_STATUS_ERR_MALFORMED
#define CONTROL_STATUS_ERR_NOT_BONDED     0x03 /* PGP_STATUS_ERR_NOT_BONDED */
#define CONTROL_STATUS_ERR_BUSY           0x04 /* PGP_STATUS_ERR_BUSY */
#define CONTROL_STATUS_ERR_INTERNAL       0x05 /* PGP_STATUS_ERR_INTERNAL */
#define CONTROL_STATUS_ERR_NOT_PROVISIONING 0x06 /* PGP_STATUS_ERR_NOT_PROVISIONING */
#define CONTROL_STATUS_ERR_OTA_NOT_ARMED  0x07 /* PGP_STATUS_ERR_OTA_NOT_ARMED */
#define CONTROL_STATUS_ERR_OTA_STATE      0x08 /* PGP_STATUS_ERR_OTA_STATE */
#define CONTROL_STATUS_ERR_NOT_FOUND      0x09 /* PGP_STATUS_ERR_NOT_FOUND */

// Legacy event-type aliases (freeze rule: keep the names). New code uses
// pgp_event_t from profile_types.h; game events go out through
// control_emit_game_event() (declared there, implemented in control.c).
#define CONTROL_EVENT_GAME_CONNECTED    0x01 /* PGP_EVENT_GAME_CONNECTED */
#define CONTROL_EVENT_GAME_DISCONNECTED 0x02 /* PGP_EVENT_GAME_DISCONNECTED */

// persisted companion settings (NVS namespace "ctrl", blob "settings").
// Field names are frozen (legacy-global freeze rule): pgpemu.c's UI still
// reads/writes them until phase C. Ranges are the frozen ones:
//   log_level       PGP_LOG_LEVEL_MIN..PGP_LOG_LEVEL_MAX (1..3)
//   max_connections PGP_MAX_CONNECTIONS_MIN..PGP_MAX_CONNECTIONS_MAX (1..4)
//   catch_mode      0..PGP_CATCH_NEW_ONLY
// Defaults: PGP_DEFAULT_LOG_LEVEL, PGP_DEFAULT_MAX_CONNECTIONS,
// PGP_DEFAULT_AUTOSPIN, PGP_DEFAULT_CATCH_MODE.
// NOTE: the per-slot wire settings (SET_/TOGGLE_ AUTOSPIN/AUTOCATCH/
// CATCH_MODE) live in the phase-B profiles module, not in this global blob.
typedef struct {
    uint8_t log_level;
    uint8_t adv_enabled;
    uint8_t max_connections;
    uint8_t led_enabled;
    uint8_t autospin;
    uint8_t catch_mode;
} control_settings_t;

// Field-specific UI mutations are applied to the current BTC-owned settings,
// not to a potentially stale whole-struct snapshot.
typedef enum {
    CONTROL_SETTING_MAX_CONNECTIONS = 0,
    CONTROL_SETTING_LED_ENABLED,
    CONTROL_SETTING_LOG_LEVEL,
    CONTROL_SETTING_ADV_ENABLED,
} control_setting_field_t;

// BTC-task-only legacy accessor. The returned pointer is live and must not be
// retained or dereferenced by UI/other tasks; use the snapshot API there.
const control_settings_t *control_get_settings(void);

// Copy a coherent settings snapshot for UI/other-task readers. This never
// returns a live pointer and is safe while BTC publishes a newer settings value.
void control_get_settings_snapshot(control_settings_t *out);

// BTC only: tracked Control links not currently represented by a game profile,
// excluding shared conn_ids for the unique total. Disconnect teardown can make
// this transiently nonzero; call control_disconnect_finalize() before publishing.
int control_active_link_count(void);

// Replace persisted settings (clamped to the frozen ranges) and apply side
// effects (advertising refresh) on BTC. On firmware the request is copied and
// marshaled with pgp_post_btc(), including when the caller is main_task.
void control_set_settings(const control_settings_t *s);
// Queue one field mutation on BTC; returns false only if it could not be queued.
// This is not an NVS commit result: UI code needing save-failure feedback must
// use a completion/status path. Failed writes stay RAM-applied and retryable.
bool control_set_setting_field(control_setting_field_t field, uint8_t value);

// FORGET_PAIRINGS is completed only after its OK indication is confirmed, all
// links have disconnected, and the BTC event path has reconciled profile state.
// These two helpers are BTC-task only; pgpemu.c calls idle after each event.
bool control_forget_pairings_pending(void);
void control_forget_pairings_idle(void);
// Finalize a disconnect after the game profile emitted its event and stopped
// its slot; duplicate GATT-app copies must not drop Control state early.
void control_disconnect_finalize(uint16_t conn_id);

// implemented in pgpemu.c — show the on-device settings overlay for a few seconds
void ui_show_settings_overlay(void);

// register the control GATT profile (call once after esp_bluedroid_enable)
void control_init(void);

// Game events: use control_emit_game_event(pgp_event_t, uint16_t game_conn_id)
// from profile_types.h (implemented in control.c). The legacy
// control_emit_event(uint8_t) was removed in phase A as the frozen header
// directs; phase C migrates the pgpemu.c call sites (see
// tmp/compat-wire-issues.md).

// route control-profile events from the main GATTS handler; returns true if handled
bool control_route_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                         esp_ble_gatts_cb_param_t *param);

#endif
