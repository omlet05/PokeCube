/*
 * profiles.c — per-slot Device Profile state (phase-B module).
 *
 * Implements the frozen profiles_* API declared in profile_types.h: four
 * slots (PGP_MAX_SLOTS), per-BDA persisted settings (autospin / catch_mode),
 * session counters and the connect/disconnect state paths. Settings writes
 * are committed per change; clean identical setters skip NVS, while failed or
 * non-canonical records stay dirty for an explicit retry. Session counters
 * are RAM-only (persistent totals are owned by lifetime_stats.c). Cross-module
 * calls (known_devices_touch, lifetime_stats_*, stats_*) stay inside the
 * phase-B file set; internal helpers are declared in
 * pokecube_modules_internal.h.
 *
 * Threading rule (frozen): BTC task only, unlocked static state, no mutexes.
 *
 * NVS layout (full doc: tmp/compat-modules-nvs.md):
 *   namespace "pgp_dev", key = 12 lowercase hex chars of the BDA,
 *   2-byte blob { autospin u8, catch_mode u8 }. New namespace; legacy
 *   "ctrl"/"storage" data is not read or migrated here.
 *
 * ---------------------------------------------------------------------------
 * Attribution — adapted reference definitions (BSD-2-Clause).
 *
 * The slot model, settings semantics and connect/disconnect behaviour are
 * adapted from the pgpemu reference firmware files pgp_handshake_multi.h/.c,
 * settings.h and stats.h/.c, licensed under the BSD 2-Clause License:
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
 */

#include "profile_types.h"
#include "pokecube_modules_internal.h"

#include "esp_log.h"
#include "nvs.h"

#include <string.h>

#define PROFILES_TAG "profiles"

#define PROFILES_NVS_NAMESPACE "pgp_dev"
#define PROFILES_SETTINGS_BLOB_LEN 2 /* { autospin u8, catch_mode u8 } */

/* All slots start empty; the static initializer keeps conn_id at the empty
 * marker even before profiles_init() runs (zero would be a valid conn_id).
 * GNU range designator: ESP-IDF and the PC tests both build with gcc. */
static pgp_slot_state_t s_slots[PGP_MAX_SLOTS] = {
    [0 ... PGP_MAX_SLOTS - 1] = { .conn_id = PGP_CONN_ID_EMPTY },
};

/* RAM-only persistence state; never added to the frozen public slot struct or
 * wire format.  A missing record and a failed write both remain retryable. */
static bool s_settings_dirty[PGP_MAX_SLOTS];

static void slot_reset(pgp_slot_state_t *s) {
    memset(s, 0, sizeof(*s));
    s->conn_id = PGP_CONN_ID_EMPTY;
}

/* ---------------------------------------------------------------------------
 * Per-BDA settings persistence ("pgp_dev" namespace).
 * ------------------------------------------------------------------------- */

static bool settings_load(const uint8_t bda[PGP_BD_ADDR_LEN], bool *autospin, uint8_t *catch_mode,
                          bool *needs_store) {
    *autospin = PGP_DEFAULT_AUTOSPIN;
    *catch_mode = PGP_DEFAULT_CATCH_MODE;
    *needs_store = true; /* missing, unreadable, or non-canonical record */
    char key[POKECUBE_BDA_HEX_KEY_LEN];
    pokecube_bda_to_hex_key(key, bda);
    uint8_t blob[PROFILES_SETTINGS_BLOB_LEN];
    nvs_handle_t handle;
    if (nvs_open(PROFILES_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false; /* namespace missing: no persisted settings yet */
    }
    size_t len = sizeof(blob);
    esp_err_t err = nvs_get_blob(handle, key, blob, &len);
    nvs_close(handle);
    if (err != ESP_OK || len != sizeof(blob)) {
        return false;
    }
        *autospin = blob[0] != 0;
    /* A corrupt catch_mode byte falls back to the frozen default. */
    *catch_mode = (blob[1] <= PGP_CATCH_NEW_ONLY) ? blob[1] : PGP_DEFAULT_CATCH_MODE;
    *needs_store = blob[0] > 1 || blob[1] > PGP_CATCH_NEW_ONLY;
    return true;
}

static bool settings_store(const uint8_t bda[PGP_BD_ADDR_LEN], bool autospin, uint8_t catch_mode) {
    char key[POKECUBE_BDA_HEX_KEY_LEN];
    pokecube_bda_to_hex_key(key, bda);
    const uint8_t blob[PROFILES_SETTINGS_BLOB_LEN] = { (uint8_t)(autospin ? 1 : 0), catch_mode };
    nvs_handle_t handle;
    if (nvs_open(PROFILES_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_blob(handle, key, blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err == ESP_OK;
}

bool profiles_erase_settings_for_bda(const uint8_t bda[PGP_BD_ADDR_LEN]) {
    char key[POKECUBE_BDA_HEX_KEY_LEN];
    pokecube_bda_to_hex_key(key, bda);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(PROFILES_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true; /* no namespace means there is nothing to erase */
    }
    if (err != ESP_OK) {
        return false;
    }
    err = nvs_erase_key(handle, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* Nothing changed: do not commit (or wear flash) for a missing key. */
        nvs_close(handle);
        return true;
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err == ESP_OK;
}

/* ---------------------------------------------------------------------------
 * Frozen API.
 * ------------------------------------------------------------------------- */

void profiles_init(void) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        slot_reset(&s_slots[i]);
    }
    memset(s_settings_dirty, 0, sizeof(s_settings_dirty));
    stats_clear_all();
    /* No lifetime/session RAM may leak across a boot or host re-init.  The
     * restart path must flush pending lifetime totals before this call. */
    lifetime_stats_init();
    /* Per-BDA settings are loaded lazily by profiles_start() (the frozen
     * connect path); there is nothing to preload while all slots are empty. */
}

bool profiles_start(uint16_t conn_id, const uint8_t bda[PGP_BD_ADDR_LEN]) {
    if (conn_id == PGP_CONN_ID_EMPTY) {
        return false; /* the empty marker can never be claimed */
    }
    int idx = -1;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_slots[i].conn_id == conn_id) {
            idx = i; /* defensive reclaim: same conn_id already has a slot */
            break;
        }
    }
    if (idx < 0) {
        for (int i = 0; i < PGP_MAX_SLOTS; i++) {
            if (s_slots[i].conn_id == PGP_CONN_ID_EMPTY) {
                idx = i; /* claim the lowest free slot */
                break;
            }
        }
        if (idx < 0) {
            return false; /* all slots busy: no state changes */
        }
    }
    /* Bluedroid reuses conn_id values: drop anything an earlier connection
     * with this id left behind (no-op when there is nothing). */
    lifetime_stats_release(conn_id);
    stats_clear_for_conn(conn_id);

    pgp_slot_state_t *s = &s_slots[idx];
    slot_reset(s);
    s->conn_id = conn_id;
    memcpy(s->bda, bda, PGP_BD_ADDR_LEN);
    bool autospin = PGP_DEFAULT_AUTOSPIN;
    uint8_t catch_mode = PGP_DEFAULT_CATCH_MODE;
    bool needs_store = true;
    bool loaded = settings_load(bda, &autospin, &catch_mode, &needs_store); /* defaults on any miss */
    /* Retry missing/failed/non-canonical records on an explicit save, but do
     * not write merely because a connection loaded its defaults. */
    s_settings_dirty[idx] = !loaded || needs_store;
    s->autospin = autospin;
    s->catch_mode = catch_mode;
    s->has_settings = true;
    s->cert_state = PGP_CERT_FRESH;
    s->warning = PGP_WARNING_NONE;
    /* session counters stay zeroed by slot_reset */

    /* One choke point: every connect marks the BDA seen. Called after the
     * slot is claimed so the eviction connected-check sees this link. */
    known_devices_touch(bda);

    ESP_LOGI(PROFILES_TAG, "[%u] slot %d started", (unsigned)conn_id, idx);
    return true;
}

void profiles_stop(uint16_t conn_id) {
    pgp_slot_state_t *s = profiles_get_slot(conn_id);
    if (s == NULL) {
        return; /* unknown conn_id: no-op */
    }
    lifetime_stats_release(conn_id);
    stats_clear_for_conn(conn_id);
    /* No state may survive: Bluedroid reuses conn_id values. */
    int idx = (int)(s - s_slots);
    slot_reset(s);
    s_settings_dirty[idx] = false;
    ESP_LOGI(PROFILES_TAG, "[%u] stopped", (unsigned)conn_id);
}

pgp_slot_state_t *profiles_get_slot(uint16_t conn_id) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_slots[i].conn_id != PGP_CONN_ID_EMPTY && s_slots[i].conn_id == conn_id) {
            return &s_slots[i];
        }
    }
    return NULL;
}

pgp_slot_state_t *profiles_get_by_idx(int idx) {
    if (idx < 0 || idx >= PGP_MAX_SLOTS) {
        return NULL;
    }
    if (s_slots[idx].conn_id == PGP_CONN_ID_EMPTY) {
        return NULL;
    }
    return &s_slots[idx];
}

int profiles_find_idx_by_bda(const uint8_t bda[PGP_BD_ADDR_LEN]) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_slots[i].conn_id != PGP_CONN_ID_EMPTY &&
            memcmp(s_slots[i].bda, bda, PGP_BD_ADDR_LEN) == 0) {
            return i;
        }
    }
    return -1;
}

static bool slot_persist_settings(int idx) {
    pgp_slot_state_t *s = &s_slots[idx];
    bool ok = settings_store(s->bda, s->autospin, s->catch_mode);
    s_settings_dirty[idx] = !ok;
    if (!ok) {
        /* Public toggles cannot return this error; keep it visible in logs. */
        ESP_LOGW(PROFILES_TAG, "could not persist settings for slot %d", idx);
    }
    return ok;
}

bool profiles_set_autospin(int idx, bool val) {
    pgp_slot_state_t *s = profiles_get_by_idx(idx);
    if (s == NULL) {
        return false;
    }
    if (s->autospin == val && !s_settings_dirty[idx]) {
        return true; /* already persisted: avoid an identical NVS write */
    }
    s->autospin = val;
    /* The RAM value stays applied on a failed write; false means it will not
     * survive a reboot unless a later retry succeeds (reference semantics). */
    return slot_persist_settings(idx);
}

bool profiles_set_catch_mode(int idx, uint8_t mode) {
    pgp_slot_state_t *s = profiles_get_by_idx(idx);
    if (s == NULL || mode > PGP_CATCH_NEW_ONLY) {
        return false;
    }
    if (s->catch_mode == mode && !s_settings_dirty[idx]) {
        return true; /* already persisted: avoid an identical NVS write */
    }
    s->catch_mode = mode;
    return slot_persist_settings(idx);
}

/* Internal checked forms let the Control service report an NVS failure
 * without changing the frozen public toggle return contract.  The public
 * wrappers retain the reference behavior: the new RAM value is returned even
 * when the write fails, and the dirty flag makes a later operation retry. */
int profiles_toggle_autospin_checked(int idx, bool *persist_ok) {
    if (persist_ok != NULL) {
        *persist_ok = false;
    }
    pgp_slot_state_t *s = profiles_get_by_idx(idx);
    if (s == NULL) {
        return -1;
    }
    s->autospin = !s->autospin;
    bool ok = slot_persist_settings(idx);
    if (persist_ok != NULL) {
        *persist_ok = ok;
    }
    return s->autospin ? 1 : 0;
}

int profiles_toggle_autospin(int idx) {
    return profiles_toggle_autospin_checked(idx, NULL);
}

int profiles_toggle_autocatch_checked(int idx, bool *persist_ok) {
    if (persist_ok != NULL) {
        *persist_ok = false;
    }
    pgp_slot_state_t *s = profiles_get_by_idx(idx);
    if (s == NULL) {
        return -1;
    }
    s->catch_mode = (s->catch_mode == PGP_CATCH_OFF) ? PGP_CATCH_ALL : PGP_CATCH_OFF;
    bool ok = slot_persist_settings(idx);
    if (persist_ok != NULL) {
        *persist_ok = ok;
    }
    return (int)s->catch_mode;
}

int profiles_toggle_autocatch(int idx) {
    return profiles_toggle_autocatch_checked(idx, NULL);
}

static void increment(uint16_t conn_id, lifetime_stat_t kind) {
    pgp_slot_state_t *s = profiles_get_slot(conn_id);
    if (s == NULL) {
        return; /* no slot: no-op */
    }
    switch (kind) {
    case LIFETIME_CAUGHT:
        s->caught++;
        break;
    case LIFETIME_FLED:
        s->fled++;
        break;
    case LIFETIME_SPIN:
        s->spin++;
        break;
    case LIFETIME_BAG_FULL:
        s->bag_full++;
        break;
    case LIFETIME_BOX_FULL:
        s->box_full++;
        break;
    case LIFETIME_BALLS_EMPTY:
        s->balls_empty++;
        break;
    default:
        return;
    }
    /* u16 counters wrap like the reference. Keep the stats entry in sync and
     * forward the event to the per-BDA lifetime totals. */
    stats_increment_for_conn(conn_id, kind);
    lifetime_stats_add(conn_id, kind);
}

void profiles_increment_caught(uint16_t conn_id) {
    increment(conn_id, LIFETIME_CAUGHT);
}

void profiles_increment_fled(uint16_t conn_id) {
    increment(conn_id, LIFETIME_FLED);
}

void profiles_increment_spin(uint16_t conn_id) {
    increment(conn_id, LIFETIME_SPIN);
}

void profiles_increment_bag_full(uint16_t conn_id) {
    increment(conn_id, LIFETIME_BAG_FULL);
}

void profiles_increment_box_full(uint16_t conn_id) {
    increment(conn_id, LIFETIME_BOX_FULL);
}

void profiles_increment_balls_empty(uint16_t conn_id) {
    increment(conn_id, LIFETIME_BALLS_EMPTY);
}

void profiles_forget_all(void) {
    /* Pending lifetime totals reach NVS before any state is dropped. */
    lifetime_stats_flush_all();
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_slots[i].conn_id != PGP_CONN_ID_EMPTY) {
            /* Release flushes (already done above) and drops the conn_id-keyed
             * lifetime entry so a later connection reusing the id cannot
             * inherit it. */
            lifetime_stats_release(s_slots[i].conn_id);
            stats_clear_for_conn(s_slots[i].conn_id);
        }
        slot_reset(&s_slots[i]);
        s_settings_dirty[i] = false;
    }
    stats_clear_all();
    /* Deliberately NOT done here (frozen): disconnecting BLE links, erasing
     * bonds, known-device records or persisted per-BDA settings. */
}
