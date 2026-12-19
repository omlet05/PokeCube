/*
 * control.c — Companion control service, phase A: wire protocol migrated to
 * the frozen profile_types.h API and to the reference semantics of
 * /tmp/pgpemu-ref/pgp_control.c, with /tmp/pgpemu-ref/control_vectors.txt as
 * the oracle. Ownership: this file and control.h only (phase A); see
 * tmp/compat-owner-plan.md. Open integration issues: tmp/compat-wire-issues.md.
 *
 * ---------------------------------------------------------------------------
 * Attribution — adapted reference code (BSD-2-Clause).
 *
 * The command-dispatch structure, wire layouts, validation rules, status
 * mapping, per-link indication/event handling and control_emit_game_event()
 * below are adapted from the pgpemu reference file pgp_control.c (and
 * pgp_control.h), licensed under the BSD 2-Clause License:
 *
 * Copyright (c) 2018, Yohanes Nugroho
 * Copyright (c) 2023, spezifisch <spezifisch23@proton.me>
 * Copyright (c) 2025, shortcuts <me@shortcuts.codes>
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 * ---------------------------------------------------------------------------
 *
 * Backend mapping (frozen API -> reference):
 *   profiles_get_by_idx/get_slot        -> get_client_state_entry_by_idx/entry
 *   profiles_set_* / profiles_toggle_*  -> set_device_* / toggle_device_*
 *   profiles_forget_all                 -> the state clear behind RESET_CLIENT_STATES
 *   stats_get_for_conn/format_runtime   -> stats.h family (query/format only)
 *   known_devices_*                     -> known_devices.h (status map below)
 *   lifetime_stats_*                    -> lifetime_stats.h
 * Reference APIs with no frozen equivalent are NOT guessed; they are listed in
 * tmp/compat-wire-issues.md (pgp_adv_get_state, dump_client_states_format,
 * crash_report_*, PGP_VALID/write_secrets, pgp_ota_*, led_output_*).
 *
 * Threading: command/state handling runs on the BTC task (reference semantics)
 * and shares unlocked static state. The public settings setter copies and
 * marshals UI requests to BTC; UI readers use a published snapshot, never the
 * legacy live pointer.
 */

#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "nvs.h"
#include "control.h"
#include "profile_types.h"
#include "pokecube_modules_internal.h" /* checked toggle persistence status */
#include "pgpemu.h"     /* MAX_VALUE_LENGTH, calculate_battery() */
#include "secrets.h"    /* MAC / DEVICE_KEY / BLOB (compile-time secrets) */

#define CONTROL_TAG "CONTROL"
#define CONTROL_APP_ID 0x56

/* Layout version of GET_DEVICE_INFO; bump on a breaking change. */
#define CONTROL_PROTOCOL_VERSION 12
/* Response payload cap: MAX_VALUE_LENGTH minus the 2-byte [status][opcode] header. */
#define CONTROL_MAX_RESPONSE_PAYLOAD (MAX_VALUE_LENGTH - 2)
#define CONTROL_VERSION_STRING "PokeCube-ESP32S3"

#ifndef configMAX_TASK_NAME_LEN
#define configMAX_TASK_NAME_LEN 16
#endif
#ifndef configTASKLIST_INCLUDE_COREID
#define configTASKLIST_INCLUDE_COREID 0
#endif

/* 128-bit UUIDs, little-endian byte order (lead byte first), base shared with pgpemu.c */
static const uint8_t uuid_base[15] = { 0x8e, 0x0d, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x09, 0x77, 0xe8, 0xbb };
static uint8_t GATTS_SERVICE_UUID_CONTROL[ESP_UUID_LEN_128];
static uint8_t GATTS_CHAR_UUID_CONTROL_COMMAND[ESP_UUID_LEN_128];
static uint8_t GATTS_CHAR_UUID_CONTROL_RESPONSE[ESP_UUID_LEN_128];
static uint8_t GATTS_CHAR_UUID_CONTROL_EVENT[ESP_UUID_LEN_128];

static const uint16_t primary_service_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t character_declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t character_client_config_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
static const uint8_t control_char_prop_write = ESP_GATT_CHAR_PROP_BIT_WRITE;
static const uint8_t control_char_prop_indicate = ESP_GATT_CHAR_PROP_BIT_INDICATE;
static const uint8_t control_char_prop_notify = ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t control_cccd_initial_value[2] = { 0x00, 0x00 };

enum {
    IDX_CONTROL_SVC,
    IDX_CHAR_CONTROL_COMMAND,
    IDX_CHAR_CONTROL_COMMAND_VAL,
    IDX_CHAR_CONTROL_RESPONSE,
    IDX_CHAR_CONTROL_RESPONSE_VAL,
    IDX_CHAR_CONTROL_RESPONSE_CFG,
    IDX_CHAR_CONTROL_EVENT,
    IDX_CHAR_CONTROL_EVENT_VAL,
    IDX_CHAR_CONTROL_EVENT_CFG,
    IDX_CONTROL_LAST,
};

/* ---------------------------------------------------------------------------
 * Frozen-range sanity checks (plan §5.6) and legacy/frozen status mapping
 * (plan §4.1): the CONTROL_STATUS_* macros must stay wire-identical to the
 * PGP_STATUS_* enum this file uses.
 * ------------------------------------------------------------------------- */
_Static_assert(PGP_MAX_SLOTS <= 4, "slot index must fit the 2-bit flags fields");
_Static_assert(PGP_CLIENT_SUMMARY_RECORD_LEN == 11, "client-summary record layout changed");
_Static_assert(PGP_KNOWN_DEVICE_WIRE_LEN == 27, "known-device record layout changed");
_Static_assert(PGP_LIFETIME_REPLY_LEN == 37, "lifetime-stats reply layout changed");
_Static_assert(sizeof(control_settings_t) == 6, "ctrl/settings blob layout changed");
_Static_assert(CONTROL_STATUS_OK == PGP_STATUS_OK, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_UNKNOWN_OPCODE == PGP_STATUS_ERR_UNKNOWN_OPCODE, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_MALFORMED == PGP_STATUS_ERR_MALFORMED_PAYLOAD, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_NOT_BONDED == PGP_STATUS_ERR_NOT_BONDED, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_BUSY == PGP_STATUS_ERR_BUSY, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_INTERNAL == PGP_STATUS_ERR_INTERNAL, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_NOT_PROVISIONING == PGP_STATUS_ERR_NOT_PROVISIONING, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_OTA_NOT_ARMED == PGP_STATUS_ERR_OTA_NOT_ARMED, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_OTA_STATE == PGP_STATUS_ERR_OTA_STATE, "status mapping drift");
_Static_assert(CONTROL_STATUS_ERR_NOT_FOUND == PGP_STATUS_ERR_NOT_FOUND, "status mapping drift");

/* ---------------------------------------------------------------------------
 * Persisted global settings (legacy blob, frozen field names/ranges/defaults).
 * Per-slot wire settings live in the phase-B profiles module, not here.
 * ------------------------------------------------------------------------- */
#define CONTROL_SETTINGS_DEFAULT_INIT \
    { \
        .log_level = PGP_DEFAULT_LOG_LEVEL, \
        .adv_enabled = 1, \
        .max_connections = PGP_DEFAULT_MAX_CONNECTIONS, \
        .led_enabled = 1, \
        .autospin = PGP_DEFAULT_AUTOSPIN, \
        .catch_mode = PGP_DEFAULT_CATCH_MODE, \
    }

static const control_settings_t settings_defaults = CONTROL_SETTINGS_DEFAULT_INIT;
static control_settings_t settings = CONTROL_SETTINGS_DEFAULT_INIT;
/* True when RAM has not been confirmed in NVS (missing/corrupt load or a
 * failed write).  Clean identical UI mutations can then avoid flash wear
 * without losing the ability to retry a failed write. */
static bool settings_dirty = true;

/* settings is BTC-owned. UI tasks read only this separately published copy;
 * the legacy control_get_settings() pointer remains restricted to BTC. */
static control_settings_t settings_ui_snapshot = CONTROL_SETTINGS_DEFAULT_INIT;
static portMUX_TYPE settings_snapshot_mux = portMUX_INITIALIZER_UNLOCKED;

#undef CONTROL_SETTINGS_DEFAULT_INIT

static bool settings_equal(const control_settings_t *a, const control_settings_t *b) {
    return a->log_level == b->log_level &&
           a->adv_enabled == b->adv_enabled &&
           a->max_connections == b->max_connections &&
           a->led_enabled == b->led_enabled &&
           a->autospin == b->autospin &&
           a->catch_mode == b->catch_mode;
}

static void settings_clamp(control_settings_t *s) {
    /* Migrate legacy persisted values (log 0..7, max_connections up to 6) to
     * the frozen ranges (plan §5.1). */
    if (s->log_level < PGP_LOG_LEVEL_MIN) s->log_level = PGP_LOG_LEVEL_MIN;
    if (s->log_level > PGP_LOG_LEVEL_MAX) s->log_level = PGP_LOG_LEVEL_MAX;
    if (s->max_connections < PGP_MAX_CONNECTIONS_MIN) s->max_connections = PGP_MAX_CONNECTIONS_MIN;
    if (s->max_connections > PGP_MAX_CONNECTIONS_MAX) s->max_connections = PGP_MAX_CONNECTIONS_MAX;
    if (s->catch_mode > PGP_CATCH_NEW_ONLY) s->catch_mode = PGP_DEFAULT_CATCH_MODE;
    s->adv_enabled = s->adv_enabled ? 1 : 0;
    s->led_enabled = s->led_enabled ? 1 : 0;
    s->autospin = s->autospin ? 1 : 0;
}

/* Called only by BTC after a settings mutation. The short critical section
 * protects the copy, not a returned live pointer. */
static void settings_publish(void) {
    portENTER_CRITICAL(&settings_snapshot_mux);
    settings_ui_snapshot = settings;
    portEXIT_CRITICAL(&settings_snapshot_mux);
}

/* Low-level write used by both normal saves and one-time boot migration.
 * Keeping this separate from settings_save() avoids showing a settings
 * overlay while control_init() is still loading the boot value. */
static bool settings_write(const control_settings_t *value) {
    bool ok = false;
    nvs_handle_t h;
    if (nvs_open("ctrl", NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t err = nvs_set_blob(h, "settings", value, sizeof(*value));
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        ok = (err == ESP_OK);
    }
    settings_dirty = !ok;
    return ok;
}

static void settings_load(void) {
    /* Always start from defaults.  In particular, a host-side re-init (and a
     * short/corrupt read on firmware) must not retain or partially overwrite
     * the previous RAM value.  NVS leaves the output untouched on errors. */
    control_settings_t loaded = settings_defaults;
    bool valid = false;
    nvs_handle_t h;
    if (nvs_open("ctrl", NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(loaded);
        esp_err_t err = nvs_get_blob(h, "settings", &loaded, &len);
        valid = (err == ESP_OK && len == sizeof(loaded));
        nvs_close(h);
    }
    if (!valid) {
        loaded = settings_defaults;
    }

    control_settings_t raw = loaded;
    settings_clamp(&loaded);
    settings = loaded;
    settings_dirty = !valid;

    /* Persist a valid legacy value once after clamping it.  Invalid-length
     * blobs are left untouched until an explicit save, rather than being
     * silently replaced during boot. */
    if (valid && !settings_equal(&raw, &loaded) && !settings_write(&loaded)) {
        ESP_LOGW(CONTROL_TAG, "could not persist migrated settings");
    }
}

static bool settings_save(void) {
    bool ok = settings_write(&settings);
    if (!ok) {
        /* Whole/field UI setters have no commit-result return channel. */
        ESP_LOGW(CONTROL_TAG, "could not persist global settings");
    }
    /* The RAM value remains applied on failure.  Publish before requesting
     * the overlay so the UI cannot render the previous settings value. */
    settings_publish();
    ui_show_settings_overlay(); /* reflect the change on the LCD (legacy behavior) */
    return ok;
}

extern uint8_t battery_char_value[1];   /* from pgpemu.c, battery percent */

typedef struct {
    control_settings_t value;
} control_settings_request_t;

static void apply_log_level(uint8_t level);

/* BTC only: all frozen profile queries made by pgp_start_advertising() stay
 * off the UI task, and the request owns its copy until this handler frees it. */
static void control_set_settings_btc(void *context) {
    control_settings_request_t *request = context;
    control_settings_t previous = settings;
    settings = request->value;
    settings_clamp(&settings);
    apply_log_level(settings.log_level);
    settings_publish();
    if (!settings_equal(&previous, &settings) || settings_dirty) {
        (void)settings_save();
    } else {
        ui_show_settings_overlay(); /* preserve notification without a write */
    }
    /* Re-evaluate for every field, not just adv_enabled: max_connections and
     * the connection target can require either a start or a stop. */
    pgp_start_advertising();
    settings_publish();
    free(request);
}

void control_set_settings(const control_settings_t *s) {
    if (s == NULL) {
        return;
    }
    control_settings_request_t *request = malloc(sizeof(*request));
    if (request == NULL) {
        ESP_LOGE(CONTROL_TAG, "could not allocate settings request");
        return;
    }
    request->value = *s;
    if (!pgp_post_btc(control_set_settings_btc, request)) {
        free(request);
        ESP_LOGE(CONTROL_TAG, "could not queue settings request on BTC");
    }
}

typedef struct {
    control_setting_field_t field;
    uint8_t value;
} control_setting_field_request_t;

static void control_set_setting_field_btc(void *context) {
    control_setting_field_request_t *request = context;
    control_settings_t previous = settings;
    switch (request->field) {
        case CONTROL_SETTING_MAX_CONNECTIONS:
            settings.max_connections = request->value;
            break;
        case CONTROL_SETTING_LED_ENABLED:
            settings.led_enabled = request->value ? 1 : 0;
            break;
        case CONTROL_SETTING_LOG_LEVEL:
            settings.log_level = request->value;
            break;
        case CONTROL_SETTING_ADV_ENABLED:
            settings.adv_enabled = request->value ? 1 : 0;
            break;
        default:
            free(request);
            return;
    }
    settings_clamp(&settings);
    apply_log_level(settings.log_level);
    settings_publish();
    if (!settings_equal(&previous, &settings) || settings_dirty) {
        (void)settings_save();
    } else {
        ui_show_settings_overlay(); /* preserve notification without a write */
    }
    pgp_start_advertising();
    settings_publish();
    free(request);
}

bool control_set_setting_field(control_setting_field_t field, uint8_t value) {
    control_setting_field_request_t *request = malloc(sizeof(*request));
    if (request == NULL) {
        return false;
    }
    request->field = field;
    request->value = value;
    if (!pgp_post_btc(control_set_setting_field_btc, request)) {
        free(request);
        return false;
    }
    return true;
}

const control_settings_t *control_get_settings(void) {
    /* Legacy live accessor: BTC callers only (see control.h). */
    return &settings;
}

void control_get_settings_snapshot(control_settings_t *out) {
    if (out == NULL) {
        return;
    }
    portENTER_CRITICAL(&settings_snapshot_mux);
    *out = settings_ui_snapshot;
    portEXIT_CRITICAL(&settings_snapshot_mux);
}

/* Frozen log-level mapping (reference settings.h): 1 = debug, 2 = info,
 * 3 = verbose, applied through esp_log_level_set ("*" = all tags). */
static void apply_log_level(uint8_t level) {
    esp_log_level_t lvl = ESP_LOG_INFO;
    if (level >= PGP_LOG_LEVEL_MAX) {
        lvl = ESP_LOG_VERBOSE;
    } else if (level <= PGP_LOG_LEVEL_MIN) {
        lvl = ESP_LOG_DEBUG;
    }
    esp_log_level_set("*", lvl);
}

/* ---------------------------------------------------------------------------
 * Control-link registry (replaces the reference's conn_id-indexed arrays, so
 * no conn_id < PGP_MAX_SLOTS assumption is made). One entry per live Control
 * link; capacity PGP_MAX_SLOTS == CONFIG_BT_ACL_CONNECTIONS bounds it.
 * ------------------------------------------------------------------------- */
typedef struct {
    bool used;
    uint16_t conn_id;
    esp_gatt_if_t gatts_if;
    uint8_t bda[PGP_BD_ADDR_LEN];
    bool bda_valid;
    bool disconnect_pending; /* deferred until game-profile teardown completes */
    bool event_subscribed;   /* event CCCD notifications on */
    uint8_t event_seq;       /* per-link sequence, reset on (re)subscribe */
    bool indicate_in_flight; /* one unconfirmed response indication per link */
} control_link_t;

static control_link_t control_links[PGP_MAX_SLOTS];

/* Links refused while FORGET_PAIRINGS is draining are tracked separately.
 * GAP disconnect is asynchronous: their conn_id must remain pending until the
 * matching DISCONNECT_EVT, otherwise the finalizer could erase too early. */
typedef struct {
    bool used;
    uint16_t conn_id;
} control_refused_link_t;
static control_refused_link_t control_refused_links[PGP_MAX_SLOTS];
static bool control_refused_overflow;

static void control_refused_add(uint16_t conn_id) {
    int free_idx = -1;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (control_refused_links[i].used && control_refused_links[i].conn_id == conn_id) {
            return;
        }
        if (!control_refused_links[i].used && free_idx < 0) {
            free_idx = i;
        }
    }
    if (free_idx >= 0) {
        control_refused_links[free_idx].used = true;
        control_refused_links[free_idx].conn_id = conn_id;
    } else {
        /* Fail closed: an untracked live link must block erasure. */
        control_refused_overflow = true;
    }
}

static void control_refused_remove(uint16_t conn_id) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (control_refused_links[i].used && control_refused_links[i].conn_id == conn_id) {
            control_refused_links[i].used = false;
            control_refused_links[i].conn_id = PGP_CONN_ID_EMPTY;
        }
    }
}

static bool control_refused_active(void) {
    if (control_refused_overflow) {
        return true;
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (control_refused_links[i].used) {
            return true;
        }
    }
    return false;
}

typedef enum {
    CONTROL_FORGET_IDLE = 0,
    CONTROL_FORGET_WAIT_CONFIRM,
    CONTROL_FORGET_DISCONNECTING,
    CONTROL_FORGET_FINALIZING,
} control_forget_state_t;

static control_forget_state_t control_forget_state;
static uint16_t control_forget_conn_id = PGP_CONN_ID_EMPTY;
static esp_gatt_if_t control_forget_gatts_if = ESP_GATT_IF_NONE;

static control_link_t *find_link(uint16_t conn_id) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (control_links[i].used && control_links[i].conn_id == conn_id) {
            return &control_links[i];
        }
    }
    return NULL;
}

static control_link_t *find_or_create_link(uint16_t conn_id, esp_gatt_if_t gatts_if) {
    control_link_t *l = find_link(conn_id);
    if (l != NULL) {
        l->gatts_if = gatts_if;
        return l;
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (!control_links[i].used) {
            memset(&control_links[i], 0, sizeof(control_links[i]));
            control_links[i].used = true;
            control_links[i].conn_id = conn_id;
            control_links[i].gatts_if = gatts_if;
            return &control_links[i];
        }
    }
    ESP_LOGW(CONTROL_TAG, "[%d] control link registry full, dropping", conn_id);
    return NULL;
}

static void drop_link(uint16_t conn_id) {
    control_link_t *l = find_link(conn_id);
    if (l != NULL) {
        memset(l, 0, sizeof(*l));
    }
}

static void link_confirm(esp_gatt_if_t gatts_if, uint16_t conn_id) {
    control_link_t *l = find_link(conn_id);
    if (l != NULL && l->gatts_if == gatts_if) {
        l->indicate_in_flight = false;
    }
}

static uint16_t control_handle_table[IDX_CONTROL_LAST];
static esp_gatt_if_t control_gatts_if = ESP_GATT_IF_NONE;
static uint8_t control_response_buffer[MAX_VALUE_LENGTH]; /* {0,0} = status OK, opcode 0 until first response */
/* Backing values for the command/event characteristics. The reference leaves
 * these NULL ("no backing value needed"), but on this project's IDF 5.3.2
 * gatts_write_attr_value_by_handle()/read_attr_value() return GATT_UNKNOWN_ERROR
 * for a NULL-backed ESP_GATT_AUTO_RSP attribute, so the peer would see ATT
 * read/write errors even though the app still gets the event. Real buffers
 * (like the legacy table had) keep ATT-level reads/writes successful; the
 * permissions and size limits below are the reference's. See
 * tmp/compat-wire-issues.md. */
static uint8_t control_command_buffer[MAX_VALUE_LENGTH];
static uint8_t control_event_buffer[PGP_EVENT_FRAME_LEN];

/* ---------------------------------------------------------------------------
 * Small helpers (reference semantics, frozen API only).
 * ------------------------------------------------------------------------- */
static void put_u16_le(uint8_t *out, uint16_t v) {
    out[0] = (uint8_t)(v & 0xFF);
    out[1] = (uint8_t)(v >> 8);
}

static void put_u32_le(uint8_t *out, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(v >> (8 * i));
    }
}

static int active_slot_count(void) {
    int n = 0;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (profiles_get_by_idx(i) != NULL) {
            n++;
        }
    }
    return n;
}

/* BTC only. Count tracked Control links not currently represented by a game
 * profile, excluding shared conn_ids so a phone using both GATT profiles is
 * counted once. This can be transiently nonzero during disconnect teardown;
 * publishers must run control_disconnect_finalize() first. */
int control_active_link_count(void) {
    int n = 0;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (control_links[i].used &&
            profiles_get_slot(control_links[i].conn_id) == NULL) {
            n++;
        }
    }
    return n;
}

/* Only the game link completes the handshake; PGP_CERT_DONE == 6 (not ">= 3"). */
static bool game_link_active(void) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_slot_state_t *e = profiles_get_by_idx(i);
        if (e != NULL && e->cert_state == PGP_CERT_DONE) {
            return true;
        }
    }
    return false;
}

static int slot_index_of_conn(uint16_t conn_id) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_slot_state_t *e = profiles_get_by_idx(i);
        if (e != NULL && e->conn_id == conn_id) {
            return i;
        }
    }
    return -1;
}

/* Frozen mapping (plan §5.5): OK->OK, NOT_FOUND->ERR_NOT_FOUND,
 * BUSY->ERR_BUSY, INTERNAL->ERR_INTERNAL. */
static uint8_t known_devices_status(known_devices_result_t result) {
    switch (result) {
        case KNOWN_DEVICES_OK:
            return PGP_STATUS_OK;
        case KNOWN_DEVICES_NOT_FOUND:
            return PGP_STATUS_ERR_NOT_FOUND;
        case KNOWN_DEVICES_BUSY:
            return PGP_STATUS_ERR_BUSY;
        default:
            return PGP_STATUS_ERR_INTERNAL;
    }
}

/* PGP_VALID() (reference) does not exist in this codebase: secrets.h exposes
 * only the compile-time MAC/DEVICE_KEY/BLOB. An all-zero set reads as "not
 * provisioned" (reference: a zero mac re-enters provisioning). Values are only
 * compared against zero, never logged. See tmp/compat-wire-issues.md. */
static bool secrets_present(void) {
    for (size_t i = 0; i < sizeof(MAC); i++) {
        if (MAC[i] != 0) return true;
    }
    for (size_t i = 0; i < sizeof(DEVICE_KEY); i++) {
        if (DEVICE_KEY[i] != 0) return true;
    }
    for (size_t i = 0; i < sizeof(BLOB); i++) {
        if (BLOB[i] != 0) return true;
    }
    return false;
}

/* Append formatted text to a bounded buffer; *off never exceeds cap-1 and the
 * reported length excludes the null terminator (reference buf_writer role). */
static void dump_append(char *buf, size_t cap, size_t *off, const char *fmt, ...) {
    if (*off >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *off, cap - *off, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= cap - *off) {
        *off = cap - 1; /* truncated: keep the null terminator out of the count */
        return;
    }
    *off += (size_t)n;
}

static char control_task_state_char(eTaskState state) {
    switch (state) {
        case eRunning:   return 'X';
        case eReady:     return 'R';
        case eBlocked:   return 'B';
        case eSuspended: return 'S';
        case eDeleted:   return 'D';
        default:         return '?';
    }
}

/* Bounded replacement for vTaskList(): the kernel fills a snapshot array and
 * every text append is capped by the actual GATT response buffer. Extra array
 * slots tolerate tasks created between the count and snapshot calls. The wire
 * remains the same UTF-8 task table followed by the heap line. */
static size_t format_task_list(char *buf, size_t cap) {
    size_t off = 0;
    UBaseType_t count = uxTaskGetNumberOfTasks();
    size_t capacity = (size_t)count + 4;
    if (capacity < (size_t)count || capacity > (size_t)((UBaseType_t)-1) ||
        capacity > SIZE_MAX / sizeof(TaskStatus_t)) {
        dump_append(buf, cap, &off, "Task list unavailable\r\n");
    } else {
        TaskStatus_t *tasks = malloc(capacity * sizeof(*tasks));
        if (tasks == NULL) {
            dump_append(buf, cap, &off, "Task list unavailable\r\n");
        } else {
            UBaseType_t actual = uxTaskGetSystemState(tasks, (UBaseType_t)capacity, NULL);
            if ((size_t)actual > capacity) {
                actual = (UBaseType_t)capacity;
            }
            int name_width = configMAX_TASK_NAME_LEN > 1 ? configMAX_TASK_NAME_LEN - 1 : 0;
            for (UBaseType_t i = 0; i < actual; i++) {
                const char *name = tasks[i].pcTaskName != NULL ? tasks[i].pcTaskName : "?";
                char state = control_task_state_char(tasks[i].eCurrentState);
#if configTASKLIST_INCLUDE_COREID == 1
                dump_append(buf, cap, &off, "%-*s\t%c\t%lu\t%lu\t%lu\t%d\r\n",
                            name_width, name, state,
                            (unsigned long)tasks[i].uxCurrentPriority,
                            (unsigned long)tasks[i].usStackHighWaterMark,
                            (unsigned long)tasks[i].xTaskNumber,
                            (int)tasks[i].xCoreID);
#else
                dump_append(buf, cap, &off, "%-*s\t%c\t%lu\t%lu\t%lu\r\n",
                            name_width, name, state,
                            (unsigned long)tasks[i].uxCurrentPriority,
                            (unsigned long)tasks[i].usStackHighWaterMark,
                            (unsigned long)tasks[i].xTaskNumber);
#endif
            }
            free(tasks);
        }
    }
    dump_append(buf, cap, &off, "\nHeap free: %lu bytes",
                (unsigned long)esp_get_free_heap_size());
    return off;
}

/* GET_CLIENT_STATES text dump. The reference dump_client_states_format() is
 * not in the frozen API (and prints session-key material, which must not be
 * reproduced); this dump uses only frozen per-slot data. Phase C may replace
 * it. See tmp/compat-wire-issues.md. */
static size_t format_client_states(char *buf, size_t cap) {
    size_t off = 0;
    dump_append(buf, cap, &off, "---CLIENTS---\nactive: %d\nbonds: %d\n",
                active_slot_count(), esp_ble_get_bond_device_num());
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_slot_state_t *e = profiles_get_by_idx(i);
        if (e == NULL) {
            dump_append(buf, cap, &off, "[%d] empty\n", i);
            continue;
        }
        pgp_session_stats_t st = { 0 };
        bool has_stats = stats_get_for_conn(e->conn_id, &st);
        dump_append(buf, cap, &off,
                    "[%d] conn_id=%u cert=%u settings=%u autospin=%u catch=%u warning=%u stats=%u\n"
                    "    caught=%u fled=%u spin=%u bag_full=%u box_full=%u balls_empty=%u\n",
                    i, (unsigned)e->conn_id, (unsigned)e->cert_state, (unsigned)e->has_settings,
                    (unsigned)e->autospin, (unsigned)e->catch_mode, (unsigned)e->warning,
                    (unsigned)has_stats,
                    (unsigned)st.caught, (unsigned)st.fled, (unsigned)st.spin,
                    (unsigned)st.bag_full, (unsigned)st.box_full, (unsigned)st.balls_empty);
    }
    return off;
}

/* ---------------------------------------------------------------------------
 * GATT database. Permissions match the reference: encrypted command write,
 * encrypted response/event read, encrypted event CCCD write.
 * ------------------------------------------------------------------------- */
static const esp_gatts_attr_db_t control_gatt_db[IDX_CONTROL_LAST] = {
    [IDX_CONTROL_SVC] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&primary_service_uuid, ESP_GATT_PERM_READ,
          ESP_UUID_LEN_128, ESP_UUID_LEN_128, GATTS_SERVICE_UUID_CONTROL }
    },
    [IDX_CHAR_CONTROL_COMMAND] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ,
          sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&control_char_prop_write }
    },
    [IDX_CHAR_CONTROL_COMMAND_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_128, GATTS_CHAR_UUID_CONTROL_COMMAND, ESP_GATT_PERM_WRITE_ENCRYPTED,
          MAX_VALUE_LENGTH, 0, control_command_buffer } /* write-only; backed so ATT writes succeed (see above) */
    },
    [IDX_CHAR_CONTROL_RESPONSE] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ,
          sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&control_char_prop_indicate }
    },
    [IDX_CHAR_CONTROL_RESPONSE_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_128, GATTS_CHAR_UUID_CONTROL_RESPONSE, ESP_GATT_PERM_READ_ENCRYPTED,
          MAX_VALUE_LENGTH, 2, control_response_buffer }
    },
    [IDX_CHAR_CONTROL_RESPONSE_CFG] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
          sizeof(uint16_t), sizeof(control_cccd_initial_value), (uint8_t *)control_cccd_initial_value }
    },
    [IDX_CHAR_CONTROL_EVENT] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_declaration_uuid, ESP_GATT_PERM_READ,
          sizeof(uint8_t), sizeof(uint8_t), (uint8_t *)&control_char_prop_notify }
    },
    [IDX_CHAR_CONTROL_EVENT_VAL] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_128, GATTS_CHAR_UUID_CONTROL_EVENT, ESP_GATT_PERM_READ_ENCRYPTED,
          PGP_EVENT_FRAME_LEN, 0, control_event_buffer } /* backed so ATT reads don't error (see above) */
    },
    [IDX_CHAR_CONTROL_EVENT_CFG] = {
        { ESP_GATT_AUTO_RSP },
        { ESP_UUID_LEN_16, (uint8_t *)&character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE_ENCRYPTED,
          sizeof(uint16_t), sizeof(control_cccd_initial_value), (uint8_t *)control_cccd_initial_value }
    },
};

/* ---------------------------------------------------------------------------
 * Response path: [status][opcode][payload] indication, one in flight per link.
 * ------------------------------------------------------------------------- */
static bool control_send_response(esp_gatt_if_t gatts_if, uint16_t conn_id,
                                  uint8_t status, uint8_t opcode,
                                  const uint8_t *payload, size_t len) {
    if (len > CONTROL_MAX_RESPONSE_PAYLOAD) {
        ESP_LOGW(CONTROL_TAG, "[%d] response payload %d truncated to %d",
                 conn_id, (int)len, CONTROL_MAX_RESPONSE_PAYLOAD);
        len = CONTROL_MAX_RESPONSE_PAYLOAD;
    }
    control_link_t *link = find_or_create_link(conn_id, gatts_if);
    if (link == NULL) {
        return false;
    }
    if (link->indicate_in_flight) {
        ESP_LOGW(CONTROL_TAG, "[%d] response dropped, indication in flight", conn_id);
        return false;
    }
    /* Static: keeps 500 bytes off the BTC stack; safe because all writes run on BTC_TASK. */
    static uint8_t frame[2 + CONTROL_MAX_RESPONSE_PAYLOAD];
    frame[0] = status;
    frame[1] = opcode;
    if (len > 0) {
        memcpy(frame + 2, payload, len);
    }
    link->indicate_in_flight = true;
    /* No CONF_EVT follows a send that never started, so free the slot on error. */
    if (esp_ble_gatts_send_indicate(gatts_if, conn_id,
                                    control_handle_table[IDX_CHAR_CONTROL_RESPONSE_VAL],
                                    (uint16_t)(len + 2), frame, true) != ESP_OK) {
        link->indicate_in_flight = false;
        return false;
    }
    return true;
}

/* Persist adv_enabled (RAM value stays applied on a failed write) and report
 * the reference status. The radio follows the setting in the caller. */
static uint8_t set_advertising_persisted(bool on) {
    uint8_t old = settings.adv_enabled;
    settings.adv_enabled = on ? 1 : 0;
    if ((old != settings.adv_enabled || settings_dirty) && !settings_save()) {
        return PGP_STATUS_ERR_INTERNAL;
    }
    return PGP_STATUS_OK;
}

/* FORGET_PAIRINGS is a confirmation-gated, two-stage operation. No profile,
 * known-device, session-key or bond state is touched while any link is live. */
bool control_forget_pairings_pending(void) {
    return control_forget_state != CONTROL_FORGET_IDLE;
}

static void control_forget_reset(void) {
    control_forget_state = CONTROL_FORGET_IDLE;
    control_forget_conn_id = PGP_CONN_ID_EMPTY;
    control_forget_gatts_if = ESP_GATT_IF_NONE;
}

static bool control_forget_links_active(void) {
    if (active_slot_count() != 0 || control_refused_active()) {
        return true;
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (control_links[i].used) {
            return true;
        }
    }
    return false;
}

typedef struct {
    uint8_t bda[PGP_BD_ADDR_LEN];
    bool bda_valid;
    esp_gatt_if_t gatts_if;
    uint16_t conn_id;
} control_forget_target_t;

static control_forget_target_t control_forget_targets[PGP_MAX_SLOTS * 2];
static size_t control_forget_target_count;

static void control_forget_add_target(const uint8_t bda[PGP_BD_ADDR_LEN], bool bda_valid,
                                      esp_gatt_if_t gatts_if, uint16_t conn_id) {
    for (size_t i = 0; i < control_forget_target_count; i++) {
        control_forget_target_t *target = &control_forget_targets[i];
        if (bda_valid && target->bda_valid &&
            memcmp(target->bda, bda, PGP_BD_ADDR_LEN) == 0) {
            return; /* one physical link can have more than one GATT app. */
        }
        if (target->conn_id == conn_id && target->gatts_if == gatts_if) {
            if (bda_valid && !target->bda_valid) {
                memcpy(target->bda, bda, PGP_BD_ADDR_LEN);
                target->bda_valid = true;
            }
            return;
        }
    }
    if (control_forget_target_count <
        sizeof(control_forget_targets) / sizeof(control_forget_targets[0])) {
        control_forget_target_t *target =
            &control_forget_targets[control_forget_target_count++];
        memset(target, 0, sizeof(*target));
        target->bda_valid = bda_valid;
        if (bda_valid) {
            memcpy(target->bda, bda, PGP_BD_ADDR_LEN);
        }
        target->gatts_if = gatts_if;
        target->conn_id = conn_id;
    }
}

static void control_forget_disconnect_links(void) {
    control_forget_target_count = 0;
    memset(control_forget_targets, 0, sizeof(control_forget_targets));
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_slot_state_t *slot = profiles_get_by_idx(i);
        if (slot != NULL) {
            control_forget_add_target(slot->bda, true, ESP_GATT_IF_NONE, slot->conn_id);
        }
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        control_link_t *link = &control_links[i];
        if (link->used) {
            control_forget_add_target(link->bda, link->bda_valid,
                                      link->gatts_if, link->conn_id);
        }
    }
    for (size_t i = 0; i < control_forget_target_count; i++) {
        control_forget_target_t *target = &control_forget_targets[i];
        /* GAP disconnects the physical link (including SUOTA/game apps). The
         * GATTS close is only a fallback for a Control connect event that did
         * not provide a usable BDA; normal links always take the GAP path. */
        esp_err_t err = target->bda_valid
                            ? esp_ble_gap_disconnect(target->bda)
                            : esp_ble_gatts_close(target->gatts_if, target->conn_id);
        if (err != ESP_OK) {
            /* Never erase after a failed disconnect request. The idle check
             * below keeps the operation pending and the pairings untouched. */
            ESP_LOGW(CONTROL_TAG, "[%u] forget disconnect request failed: %d",
                     (unsigned)target->conn_id, (int)err);
        }
    }
    control_forget_pairings_idle();
}

static void control_erase_pairings(void) {
    /* Reaching this function proves there are no public slots or Control links.
     * profiles_forget_all() still flushes any pending lifetime totals. */
    profiles_forget_all();

    static uint8_t known_buf[PGP_KNOWN_DEVICES_LIST_MAX_LEN];
    size_t known_len = 0;
    known_devices_result_t list_result =
        known_devices_list(known_buf, sizeof(known_buf), &known_len);
    if (list_result == KNOWN_DEVICES_OK && known_len >= 1 &&
        known_len <= sizeof(known_buf)) {
        uint8_t count = known_buf[0];
        size_t available = (known_len - 1) / PGP_KNOWN_DEVICE_WIRE_LEN;
        if (count <= available && count <= PGP_KNOWN_DEVICES_MAX &&
            known_len == 1 + (size_t)count * PGP_KNOWN_DEVICE_WIRE_LEN) {
            for (uint8_t i = 0; i < count; i++) {
                const uint8_t *bda = known_buf + 1 + (size_t)i * PGP_KNOWN_DEVICE_WIRE_LEN;
                known_devices_result_t result = known_devices_forget(bda);
                if (result != KNOWN_DEVICES_OK && result != KNOWN_DEVICES_NOT_FOUND) {
                    /* No address or key material is logged. The link is already
                     * offline, so a retry cannot erase a live session here. */
                    ESP_LOGW(CONTROL_TAG, "known-device erase failed: %d", (int)result);
                }
            }
        } else {
            ESP_LOGW(CONTROL_TAG, "known-device list had an invalid length");
        }
    } else if (list_result != KNOWN_DEVICES_OK) {
        ESP_LOGW(CONTROL_TAG, "known-device list failed: %d", (int)list_result);
    }

    int n = esp_ble_get_bond_device_num();
    if (n > 0) {
        static esp_ble_bond_dev_t list[PGP_KNOWN_DEVICES_MAX];
        if (n > PGP_KNOWN_DEVICES_MAX) n = PGP_KNOWN_DEVICES_MAX;
        if (esp_ble_get_bond_device_list(&n, list) == ESP_OK) {
            for (int i = 0; i < n; i++) {
                (void)esp_ble_remove_bond_device(list[i].bd_addr);
            }
        } else {
            ESP_LOGW(CONTROL_TAG, "bond list failed during forget");
        }
    }
}

void control_forget_pairings_idle(void) {
    if (control_forget_state != CONTROL_FORGET_DISCONNECTING ||
        control_forget_links_active()) {
        return;
    }

    /* FINALIZING closes the advertising gate and prevents re-entry. All
     * profile/handshake reconciliation has completed before the last idle
     * check, so the strong pokecube_erase_session_keys() hook remains intact. */
    control_forget_state = CONTROL_FORGET_FINALIZING;
    pgp_stop_advertising();
    control_erase_pairings();
    fflush(stdout);
    esp_restart(); /* reference-compatible: forget, then reboot cleanly. */
    /* Only a host mock returns from esp_restart(). */
    control_forget_reset();
}

/* Called by pgpemu.c after the game-profile disconnect callback has emitted
 * its event and released the profile slot. This avoids dropping a Control
 * link on an earlier duplicate GATT-app disconnect copy. */
void control_disconnect_finalize(uint16_t conn_id) {
    if (profiles_get_slot(conn_id) == NULL) {
        drop_link(conn_id);
    }
    control_forget_pairings_idle();
}

static void control_handle_command(esp_gatt_if_t gatts_if, uint16_t conn_id,
                                   const uint8_t *data, uint16_t len) {
    if (len < 1) {
        control_send_response(gatts_if, conn_id, PGP_STATUS_ERR_MALFORMED_PAYLOAD, 0, NULL, 0);
        return;
    }
    uint8_t opcode = data[0];
    ESP_LOGI(CONTROL_TAG, "cmd op=0x%02x len=%d", opcode, len);
    const uint8_t *payload = data + 1;
    uint16_t plen = (uint16_t)(len - 1);
    /* Static: keeps ~500 bytes off the BTC stack; safe because all writes run on BTC_TASK. */
    static uint8_t resp[CONTROL_MAX_RESPONSE_PAYLOAD];
    size_t rlen = 0;
    uint8_t status = PGP_STATUS_OK;

    switch (opcode) {
        case CONTROL_OP_HELP: {
            /* Byte-list form kept (legacy); lists only operations this firmware
             * actually supports. PROVISION_SECRETS (0x17) and the OTA ops
             * (0x19-0x1C) are deliberately absent: they always fail here. The
             * reference's UART-style text menu would advertise commands this
             * port does not have. */
            static const uint8_t ops[] = {
                CONTROL_OP_HELP, CONTROL_OP_GET_GLOBAL_SETTINGS, CONTROL_OP_SAVE_SETTINGS,
                CONTROL_OP_RESTART, CONTROL_OP_GET_LED_STATE, CONTROL_OP_CYCLE_LOG_LEVEL,
                CONTROL_OP_GET_RUNTIME_STATS, CONTROL_OP_GET_TASK_LIST,
                CONTROL_OP_ADVERTISE_START, CONTROL_OP_ADVERTISE_STOP,
                CONTROL_OP_GET_CLIENT_STATES, CONTROL_OP_RESET_CLIENT_STATES,
                CONTROL_OP_SET_MAX_CONNECTIONS, CONTROL_OP_TOGGLE_AUTOSPIN,
                CONTROL_OP_TOGGLE_AUTOCATCH, CONTROL_OP_GET_CLIENT_SUMMARY,
                CONTROL_OP_GET_DEVICE_INFO, CONTROL_OP_SET_AUTOSPIN, CONTROL_OP_SET_AUTOCATCH,
                CONTROL_OP_SET_LOG_LEVEL, CONTROL_OP_FORGET_PAIRINGS,
                CONTROL_OP_LIST_KNOWN_DEVICES, CONTROL_OP_RENAME_KNOWN_DEVICE,
                CONTROL_OP_FORGET_KNOWN_DEVICE, CONTROL_OP_GET_LIFETIME_STATS,
                CONTROL_OP_RESET_LIFETIME_STATS, CONTROL_OP_GET_CRASH_REPORT,
                CONTROL_OP_CLEAR_CRASH_REPORT, CONTROL_OP_SET_CATCH_MODE,
                CONTROL_OP_SET_LED_ENABLED, CONTROL_OP_GET_BATTERY,
            };
            memcpy(resp, ops, sizeof(ops));
            rlen = sizeof(ops);
            break;
        }
        case CONTROL_OP_GET_GLOBAL_SETTINGS: {
            /* [logLevel, advEnabled, activeConnections, maxConnections, advActive, ledEnabled] */
            resp[0] = settings.log_level;
            resp[1] = settings.adv_enabled ? 1 : 0;
            resp[2] = (uint8_t)active_slot_count();
            resp[3] = settings.max_connections;
            resp[4] = pgp_advertising_active() ? 1 : 0; /* completed GAP state */
            resp[5] = settings.led_enabled ? 1 : 0;
            rlen = 6;
            break;
        }
        case CONTROL_OP_SAVE_SETTINGS:
            /* The reference also persists per-device settings here; no frozen
             * bulk API exists (phase-B setters persist per change). See issues. */
            status = settings_save() ? PGP_STATUS_OK : PGP_STATUS_ERR_INTERNAL;
            break;
        case CONTROL_OP_RESTART:
            /* Do not acknowledge or perform a restart when pending totals
             * could not be written.  The frozen wire format is unchanged;
             * failure now returns INTERNAL instead of losing RAM-only counts. */
            if (!lifetime_stats_flush_all_checked()) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            control_send_response(gatts_if, conn_id, PGP_STATUS_OK, opcode, NULL, 0);
            vTaskDelay(200 / portTICK_PERIOD_MS); /* legacy: let the indication go out */
            esp_restart();
            return; /* unreachable */
        case CONTROL_OP_GET_LED_STATE:
            /* get_led_advertising() (reference) is absent; the persisted setting
             * is the real LED state this codebase has. See issues file. */
            resp[0] = settings.led_enabled ? 1 : 0;
            rlen = 1;
            break;
        case CONTROL_OP_CYCLE_LOG_LEVEL: {
            uint8_t cur = settings.log_level;
            if (cur < PGP_LOG_LEVEL_MIN || cur > PGP_LOG_LEVEL_MAX) {
                cur = PGP_DEFAULT_LOG_LEVEL;
            }
            uint8_t next = (cur >= PGP_LOG_LEVEL_MAX) ? PGP_LOG_LEVEL_MIN : (uint8_t)(cur + 1);
            settings.log_level = next; /* RAM value stays applied on a failed write */
            if (!settings_save()) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            apply_log_level(next);
            resp[0] = next;
            rlen = 1;
            break;
        }
        case CONTROL_OP_GET_RUNTIME_STATS:
            /* Reference semantics: the phase-B stats text only (the legacy
             * ---RUNTIME--- uptime/heap/battery block is gone; uptime/heap stay
             * in GET_DEVICE_INFO, battery in GET_BATTERY). */
            rlen = stats_format_runtime((char *)resp, sizeof(resp));
            break;
        case CONTROL_OP_GET_TASK_LIST:
            rlen = format_task_list((char *)resp, sizeof(resp));
            break;
        case CONTROL_OP_ADVERTISE_START:
            status = set_advertising_persisted(true);
            pgp_start_advertising(); /* gate keys, enabled flag and connection target */
            break;
        case CONTROL_OP_ADVERTISE_STOP:
            status = set_advertising_persisted(false);
            pgp_start_advertising(); /* the same helper performs the stop */
            break;
        case CONTROL_OP_GET_CLIENT_STATES:
            rlen = format_client_states((char *)resp, sizeof(resp));
            break;
        case CONTROL_OP_RESET_CLIENT_STATES:
            /* Never clear live handshake/profile state underneath a connected
             * game link. The caller can retry after the links disconnect. */
            if (control_forget_pairings_pending() || active_slot_count() != 0) {
                status = PGP_STATUS_ERR_BUSY;
                break;
            }
            /* No live game links: this is the frozen state-only reset. */
            profiles_forget_all();
            break;
        case CONTROL_OP_SET_MAX_CONNECTIONS: {
            if (plen < 1 || payload[0] < PGP_MAX_CONNECTIONS_MIN || payload[0] > PGP_MAX_CONNECTIONS_MAX) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            uint8_t old = settings.max_connections;
            settings.max_connections = payload[0];
            if ((old != payload[0] || settings_dirty) && !settings_save()) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            /* The new target can make the common gate start or stop radio. */
            pgp_start_advertising();
            break; /* reference responds with no payload for this op */
        }
        case CONTROL_OP_TOGGLE_AUTOSPIN: {
            if (plen < 1 || payload[0] >= PGP_MAX_SLOTS) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            bool persisted = false;
            int v = profiles_toggle_autospin_checked(payload[0], &persisted);
            if (v < 0) {
                /* Empty slot: a bad slot index, like the SET ops. */
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            if (!persisted) {
                /* The frozen public toggle keeps its new-value return on an
                 * NVS error; the checked internal form lets us report it. */
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            resp[0] = (uint8_t)v;
            rlen = 1;
            break;
        }
        case CONTROL_OP_TOGGLE_AUTOCATCH: {
            if (plen < 1 || payload[0] >= PGP_MAX_SLOTS) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            bool persisted = false;
            int v = profiles_toggle_autocatch_checked(payload[0], &persisted);
            if (v < 0) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            if (!persisted) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            /* The toggle only yields OFF (0) or ALL (1), matching the
             * reference's boolean reply. */
            resp[0] = (uint8_t)v;
            rlen = 1;
            break;
        }
        case CONTROL_OP_GET_CLIENT_SUMMARY: {
            /* Exactly PGP_MAX_SLOTS records of PGP_CLIENT_SUMMARY_RECORD_LEN
             * bytes; empty slot = conn_id 0xFFFF, rest 0. Counters and the
             * has_stats flag come from stats_get_for_conn() per the reference;
             * settings/cert/warning from the slot. */
            size_t off = 0;
            for (int i = 0; i < PGP_MAX_SLOTS; i++) {
                pgp_slot_state_t *e = profiles_get_by_idx(i);
                uint16_t cid = e ? e->conn_id : PGP_CONN_ID_EMPTY;
                uint8_t flags = 0;
                uint8_t autospin = 0;
                uint8_t catch_mode = 0;
                pgp_session_stats_t st = { 0 };
                if (e != NULL) {
                    if (e->has_settings) {
                        flags |= PGP_SUMMARY_FLAG_SETTINGS;
                        autospin = e->autospin ? 1 : 0;
                        catch_mode = e->catch_mode;
                    }
                    if (stats_get_for_conn(e->conn_id, &st)) {
                        flags |= PGP_SUMMARY_FLAG_STATS;
                    }
                    if (e->cert_state == PGP_CERT_DONE) { /* DONE == 6 */
                        flags |= PGP_SUMMARY_FLAG_DONE;
                    }
                    flags |= (uint8_t)((e->warning & 0x03) << PGP_SUMMARY_FLAG_WARNING_SHIFT);
                }
                resp[off++] = (uint8_t)(cid & 0xFF);
                resp[off++] = (uint8_t)(cid >> 8);
                resp[off++] = flags;
                resp[off++] = autospin;
                resp[off++] = catch_mode;
                put_u16_le(resp + off, st.caught);
                off += 2;
                put_u16_le(resp + off, st.fled);
                off += 2;
                put_u16_le(resp + off, st.spin);
                off += 2;
            }
            rlen = off; /* == PGP_MAX_SLOTS * PGP_CLIENT_SUMMARY_RECORD_LEN */
            break;
        }
        case CONTROL_OP_GET_DEVICE_INFO: {
            resp[0] = CONTROL_PROTOCOL_VERSION;         /* 12 (0x0c) */
            resp[1] = PGP_MAX_SLOTS;                    /* capability byte: 4 (was hardcoded 6) */
            resp[2] = (uint8_t)esp_reset_reason();      /* real reset reason */
            put_u32_le(resp + 3, (uint32_t)(esp_timer_get_time() / 1000000ULL));
            put_u32_le(resp + 7, esp_get_free_heap_size());
            put_u32_le(resp + 11, esp_get_minimum_free_heap_size());
            resp[15] = secrets_present() ? 0x00 : 0x01; /* bit 0: provisioning mode */
            size_t vlen = strlen(CONTROL_VERSION_STRING);
            memcpy(resp + 16, CONTROL_VERSION_STRING, vlen);
            rlen = 16 + vlen;
            break;
        }
        case CONTROL_OP_SET_AUTOSPIN:
        case CONTROL_OP_SET_AUTOCATCH: {
            /* [slot][0|1]; an empty slot is a bad slot index, not an internal error. */
            if (plen < 2 || payload[0] >= PGP_MAX_SLOTS || payload[1] > 1) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            pgp_slot_state_t *slot = profiles_get_by_idx(payload[0]);
            if (slot == NULL || !slot->has_settings) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            bool val = payload[1] == 1;
            /* SET_AUTOCATCH fix: it now writes the catch mode (ALL/OFF), not autospin. */
            bool ok = (opcode == CONTROL_OP_SET_AUTOSPIN)
                          ? profiles_set_autospin(payload[0], val)
                          : profiles_set_catch_mode(payload[0], val ? PGP_CATCH_ALL : PGP_CATCH_OFF);
            if (!ok) {
                /* Persist failed; the RAM value stays applied (reference semantics). */
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            resp[0] = payload[1]; /* reference 1-byte value format, not a full echo */
            rlen = 1;
            break;
        }
        case CONTROL_OP_SET_CATCH_MODE: {
            if (plen < 2 || payload[0] >= PGP_MAX_SLOTS || payload[1] > PGP_CATCH_NEW_ONLY) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            pgp_slot_state_t *slot = profiles_get_by_idx(payload[0]);
            if (slot == NULL || !slot->has_settings) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            if (!profiles_set_catch_mode(payload[0], payload[1])) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            resp[0] = payload[1];
            rlen = 1;
            break;
        }
        case CONTROL_OP_SET_LOG_LEVEL: {
            if (plen < 1 || payload[0] < PGP_LOG_LEVEL_MIN || payload[0] > PGP_LOG_LEVEL_MAX) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            uint8_t old = settings.log_level;
            settings.log_level = payload[0];
            apply_log_level(payload[0]);
            if ((old != payload[0] || settings_dirty) && !settings_save()) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            resp[0] = payload[0];
            rlen = 1;
            break;
        }
        case CONTROL_OP_SET_LED_ENABLED: {
            if (plen != 1 || payload[0] > 1) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            uint8_t old = settings.led_enabled;
            settings.led_enabled = payload[0];
            /* led_output_set_enabled() (reference) is absent; pgpemu.c reads
             * settings.led_enabled. Phase C owns the LED side effect. */
            if ((old != settings.led_enabled || settings_dirty) && !settings_save()) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            resp[0] = payload[0];
            rlen = 1;
            break;
        }
        case CONTROL_OP_FORGET_PAIRINGS: {
            if (control_forget_pairings_pending()) {
                status = PGP_STATUS_ERR_BUSY;
                break;
            }
            /* Answer first, but do not erase yet. The matching Control CONF_EVT
             * starts disconnects; erasure happens only after every link is gone. */
            control_forget_state = CONTROL_FORGET_WAIT_CONFIRM;
            control_forget_conn_id = conn_id;
            control_forget_gatts_if = gatts_if;
            if (!control_send_response(gatts_if, conn_id, PGP_STATUS_OK, opcode, NULL, 0)) {
                control_forget_reset();
            }
            return; /* OK indication already sent, or could not be queued. */
        }
        case CONTROL_OP_LIST_KNOWN_DEVICES: {
            size_t out_len = 0;
            status = known_devices_status(known_devices_list(resp, sizeof(resp), &out_len));
            rlen = out_len;
            break;
        }
        case CONTROL_OP_RENAME_KNOWN_DEVICE: {
            /* bda[6] then 0..PGP_DEVICE_NAME_LEN-1 printable ASCII bytes. */
            bool printable = plen >= PGP_BD_ADDR_LEN && plen < PGP_BD_ADDR_LEN + PGP_DEVICE_NAME_LEN;
            for (size_t i = PGP_BD_ADDR_LEN; printable && i < plen; i++) {
                printable = payload[i] >= 0x20 && payload[i] <= 0x7E;
            }
            status = printable
                         ? known_devices_status(known_devices_rename(payload, (const char *)payload + PGP_BD_ADDR_LEN,
                                                                     plen - PGP_BD_ADDR_LEN))
                         : PGP_STATUS_ERR_MALFORMED_PAYLOAD;
            break;
        }
        case CONTROL_OP_FORGET_KNOWN_DEVICE:
            status = (plen == PGP_BD_ADDR_LEN)
                         ? known_devices_status(known_devices_forget(payload))
                         : PGP_STATUS_ERR_MALFORMED_PAYLOAD;
            break;
        case CONTROL_OP_GET_LIFETIME_STATS: {
            /* flags u8 (bit 0: connected now), lifetime 6 x u32 LE, session 6 x u16 LE */
            if (plen != PGP_BD_ADDR_LEN) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            if (!known_devices_contains(payload)) {
                status = PGP_STATUS_ERR_NOT_FOUND;
                break;
            }
            uint32_t total[LIFETIME_STAT_COUNT];
            uint16_t session[LIFETIME_STAT_COUNT];
            bool connected = false;
            lifetime_stats_get(payload, total, session, &connected);
            resp[0] = connected ? PGP_LIFETIME_FLAG_CONNECTED : 0;
            for (int i = 0; i < LIFETIME_STAT_COUNT; i++) {
                put_u32_le(resp + 1 + 4 * i, total[i]);
                put_u16_le(resp + 25 + 2 * i, session[i]);
            }
            rlen = PGP_LIFETIME_REPLY_LEN;
            break;
        }
        case CONTROL_OP_RESET_LIFETIME_STATS:
            if (plen != PGP_BD_ADDR_LEN) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            if (!known_devices_contains(payload)) {
                status = PGP_STATUS_ERR_NOT_FOUND;
                break;
            }
            if (!lifetime_stats_reset(payload)) {
                status = PGP_STATUS_ERR_INTERNAL;
                break;
            }
            break;
        case CONTROL_OP_GET_CRASH_REPORT:
            if (plen != 0) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            /* crash_report_encode() (reference) is absent from the frozen API
             * and this codebase: report "no crash report" (matches the
             * crash_report_none vector). See tmp/compat-wire-issues.md. */
            resp[0] = 0;
            rlen = 1;
            break;
        case CONTROL_OP_CLEAR_CRASH_REPORT:
            if (plen != 0) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            if (game_link_active()) {
                /* The erase stalls the flash cache, which a live game link
                 * cannot afford (reference). */
                status = PGP_STATUS_ERR_BUSY;
                break;
            }
            /* crash_report_clear() is absent; there is nothing to erase. */
            break;
        case CONTROL_OP_GET_BATTERY: {
            if (plen != 0) {
                status = PGP_STATUS_ERR_MALFORMED_PAYLOAD;
                break;
            }
            uint32_t mv = calculate_battery();
            resp[0] = 1;                     /* battery present (this firmware always has one) */
            resp[1] = battery_char_value[0]; /* percent */
            put_u16_le(resp + 2, (uint16_t)mv);
            rlen = 4;
            break;
        }
        case CONTROL_OP_PROVISION_SECRETS:
            /* write_secrets()/PGP_VALID() (reference) do not exist here;
             * secrets are compile-time (secrets.h). Always "not provisioning". */
            status = PGP_STATUS_ERR_NOT_PROVISIONING;
            break;
        case CONTROL_OP_OTA_BEGIN:
        case CONTROL_OP_OTA_DATA:
        case CONTROL_OP_OTA_END:
        case CONTROL_OP_OTA_ABORT:
            /* pgp_ota_* (reference) is absent: OTA is not supported in this port. */
            status = PGP_STATUS_ERR_OTA_NOT_ARMED;
            break;
        default:
            status = PGP_STATUS_ERR_UNKNOWN_OPCODE;
            break;
    }
    /* Publish one coherent value after the BTC command has finished mutating
     * settings; UI tasks never read the live settings object. */
    settings_publish();
    (void)control_send_response(gatts_if, conn_id, status, opcode, resp, rlen);
}

/* ---------------------------------------------------------------------------
 * Game-event notifications (frozen control_emit_game_event): notify every
 * subscribed Control link with [seq][type][slot]; per-link seq from 0, reset
 * on (re)subscribe; no-op for an unknown game_conn_id. BTC task only.
 * ------------------------------------------------------------------------- */
void control_emit_game_event(pgp_event_t type, uint16_t game_conn_id) {
    int slot = slot_index_of_conn(game_conn_id);
    if (slot < 0) {
        return;
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        control_link_t *l = &control_links[i];
        if (!l->used || !l->event_subscribed) {
            continue;
        }
        uint8_t frame[PGP_EVENT_FRAME_LEN];
        frame[0] = l->event_seq++;
        frame[1] = (uint8_t)type;
        frame[2] = (uint8_t)slot;
        /* A lost send shows up as a seq gap in the app, which then refreshes. */
        esp_ble_gatts_send_indicate(l->gatts_if, l->conn_id,
                                    control_handle_table[IDX_CHAR_CONTROL_EVENT_VAL],
                                    sizeof(frame), frame, false); /* notification */
    }
}

static void control_gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                                        esp_ble_gatts_cb_param_t *param) {
    switch (event) {
        case ESP_GATTS_REG_EVT: {
            control_gatts_if = gatts_if;
            esp_err_t ret = esp_ble_gatts_create_attr_tab(control_gatt_db, gatts_if, IDX_CONTROL_LAST, 0);
            if (ret != ESP_OK) {
                ESP_LOGE(CONTROL_TAG, "create attr table for control failed, error code = %x", ret);
            }
            break;
        }
        case ESP_GATTS_CREAT_ATTR_TAB_EVT: {
            if (param->add_attr_tab.status != ESP_GATT_OK) {
                ESP_LOGE(CONTROL_TAG, "create attr table failed, status=%x", param->add_attr_tab.status);
                break;
            }
            memcpy(control_handle_table, param->add_attr_tab.handles, sizeof(control_handle_table));
            esp_err_t err = esp_ble_gatts_start_service(control_handle_table[IDX_CONTROL_SVC]);
            if (err != ESP_OK) {
                ESP_LOGE(CONTROL_TAG, "failed starting service: %d", err);
            }
            ESP_LOGI(CONTROL_TAG, "control service started, cmd_val=%d resp_val=%d resp_cfg=%d evt_val=%d",
                     control_handle_table[IDX_CHAR_CONTROL_COMMAND_VAL],
                     control_handle_table[IDX_CHAR_CONTROL_RESPONSE_VAL],
                     control_handle_table[IDX_CHAR_CONTROL_RESPONSE_CFG],
                     control_handle_table[IDX_CHAR_CONTROL_EVENT_VAL]);
            break;
        }
        case ESP_GATTS_WRITE_EVT: {
            uint16_t handle = param->write.handle;
            if (handle == control_handle_table[IDX_CHAR_CONTROL_COMMAND_VAL]) {
                control_handle_command(gatts_if, param->write.conn_id, param->write.value, param->write.len);
            } else if (handle == control_handle_table[IDX_CHAR_CONTROL_RESPONSE_CFG]) {
                /* Client toggling indications on/off — ESP_GATT_AUTO_RSP already
                 * handled the CCCD write itself; nothing else to do. */
                ESP_LOGD(CONTROL_TAG, "[%d] control response indicate CCCD write", param->write.conn_id);
            } else if (handle == control_handle_table[IDX_CHAR_CONTROL_EVENT_CFG]) {
                uint16_t conn = param->write.conn_id;
                if (param->write.len >= 1) {
                    control_link_t *link = find_or_create_link(conn, gatts_if);
                    if (link != NULL) {
                        bool on = (param->write.value[0] & 1) != 0;
                        if (on && !link->event_subscribed) {
                            link->event_seq = 0; /* (re)subscribe resets the per-link sequence */
                        }
                        link->event_subscribed = on;
                        link->gatts_if = gatts_if;
                    }
                }
            }
            break;
        }
        default:
            break;
    }
}

void control_init(void) {
    GATTS_SERVICE_UUID_CONTROL[0] = 0x40;
    GATTS_CHAR_UUID_CONTROL_COMMAND[0] = 0x41;
    GATTS_CHAR_UUID_CONTROL_RESPONSE[0] = 0x42;
    GATTS_CHAR_UUID_CONTROL_EVENT[0] = 0x43;
    memcpy(GATTS_SERVICE_UUID_CONTROL + 1, uuid_base, 15);
    memcpy(GATTS_CHAR_UUID_CONTROL_COMMAND + 1, uuid_base, 15);
    memcpy(GATTS_CHAR_UUID_CONTROL_RESPONSE + 1, uuid_base, 15);
    memcpy(GATTS_CHAR_UUID_CONTROL_EVENT + 1, uuid_base, 15);

    settings_load();
    settings_publish();
    apply_log_level(settings.log_level); /* honor the persisted level from boot */
    ESP_LOGI(CONTROL_TAG, "settings: log=%d adv=%d maxconn=%d led=%d autospin=%d catch=%d",
             settings.log_level, settings.adv_enabled, settings.max_connections,
             settings.led_enabled, settings.autospin, settings.catch_mode);
    /* NOTE: bluedroid has a single global GATTS callback (registered in pgpemu.c);
     * pgpemu.c routes our events to control_route_event(). */
    esp_ble_gatts_app_register(CONTROL_APP_ID);
}

// Route events belonging to the control profile from the main GATTS handler.
// Returns true if the event was handled here.
bool control_route_event(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                         esp_ble_gatts_cb_param_t *param) {
    /* Once the OK indication has been confirmed, refuse new physical links
     * until the forget/restart sequence finishes. This is explicit teardown,
     * not automatic reconnect behavior. */
    if (event == ESP_GATTS_CONNECT_EVT &&
        (control_forget_state == CONTROL_FORGET_DISCONNECTING ||
         control_forget_state == CONTROL_FORGET_FINALIZING)) {
        /* Keep the refused connection pending until its asynchronous
         * disconnect completes. Never let the idle finalizer erase underneath
         * this link, including when the disconnect request itself fails. */
        control_refused_add(param->connect.conn_id);
        esp_err_t err = esp_ble_gap_disconnect(param->connect.remote_bda);
        if (err != ESP_OK) {
            ESP_LOGW(CONTROL_TAG, "refused link disconnect failed; forget remains pending: %d",
                     (int)err);
        }
        return true;
    }

    /* conn_id is stack-global, so CONNECT/DISCONNECT lifecycle is observed on
     * every app copy. CONF_EVT is different: only the Control gatts_if may
     * clear a Control indication or advance the forget state machine. */
    switch (event) {
        case ESP_GATTS_CONF_EVT:
            if (control_gatts_if != ESP_GATT_IF_NONE && gatts_if == control_gatts_if) {
                link_confirm(gatts_if, param->conf.conn_id);
                if (control_forget_state == CONTROL_FORGET_WAIT_CONFIRM &&
                    gatts_if == control_forget_gatts_if &&
                    param->conf.conn_id == control_forget_conn_id) {
                    /* A failed indication is not an authorization to erase.
                     * Require both a successful status and our response handle. */
                    if (param->conf.status == ESP_GATT_OK &&
                        param->conf.handle == control_handle_table[IDX_CHAR_CONTROL_RESPONSE_VAL]) {
                        control_forget_state = CONTROL_FORGET_DISCONNECTING;
                        control_forget_disconnect_links();
                    } else {
                        ESP_LOGW(CONTROL_TAG, "forget confirmation failed; pairings kept");
                        control_forget_reset();
                    }
                }
            }
            break;
        case ESP_GATTS_DISCONNECT_EVT: {
            uint16_t conn_id = param->disconnect.conn_id;
            control_refused_remove(conn_id);
            if (control_forget_state == CONTROL_FORGET_WAIT_CONFIRM &&
                conn_id == control_forget_conn_id) {
                /* The requesting link disappeared before its OK was confirmed:
                 * cancel rather than performing an unconfirmed destructive op. */
                control_forget_reset();
            }
            /* A game disconnect can have several GATT-app copies. Keep the
             * Control link until pgpemu.c has emitted GAME_DISCONNECTED and
             * torn down the profile; Control-only links can be dropped now. */
            if (profiles_get_slot(conn_id) == NULL) {
                drop_link(conn_id);
            } else {
                control_link_t *link = find_link(conn_id);
                if (link != NULL) {
                    link->disconnect_pending = true;
                }
            }
            break;
        }
        case ESP_GATTS_CONNECT_EVT: {
            uint16_t conn_id = param->connect.conn_id;
            control_link_t *existing = find_link(conn_id);
            /* Duplicate app copies for the same physical connection are
             * idempotent. Only a different BDA proves conn_id reuse. */
            if (existing != NULL &&
                (existing->disconnect_pending ||
                 (existing->bda_valid &&
                  memcmp(existing->bda, param->connect.remote_bda, PGP_BD_ADDR_LEN) != 0))) {
                /* A completed/pending teardown or a different BDA proves that
                 * this is a new session, even when the stack reuses conn_id. */
                drop_link(conn_id);
            }
            if (control_gatts_if != ESP_GATT_IF_NONE && gatts_if == control_gatts_if) {
                control_link_t *link = find_or_create_link(conn_id, gatts_if);
                if (link != NULL) {
                    memcpy(link->bda, param->connect.remote_bda, PGP_BD_ADDR_LEN);
                    link->bda_valid = true;
                    link->gatts_if = gatts_if;
                }
            }
            break;
        }
        default:
            break;
    }

    bool handled = false;
    if (event == ESP_GATTS_REG_EVT && param->reg.app_id == CONTROL_APP_ID) {
        control_gatts_event_handler(event, gatts_if, param);
        handled = true;
    } else if (control_gatts_if != ESP_GATT_IF_NONE && gatts_if == control_gatts_if) {
        control_gatts_event_handler(event, gatts_if, param);
        handled = true;
    }
    if (handled && event == ESP_GATTS_DISCONNECT_EVT) {
        /* Game-profile disconnects are finalized by pgpemu.c after profiles_stop
         * and handshake reconciliation; Control-only links can finish here. */
        control_forget_pairings_idle();
    }
    return handled;
}
