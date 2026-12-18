/*
 * lifetime_stats.c — per-BDA NVS-backed lifetime totals (phase-B module).
 *
 * Implements the frozen lifetime_stats_* API declared in profile_types.h.
 * Counts accrue in a small conn_id-keyed RAM table (one entry per live
 * connection) and reach NVS after LIFETIME_FLUSH_EVERY pending events, on
 * disconnect (lifetime_stats_release) and before a restart
 * (lifetime_stats_flush_all). A failed write keeps the count pending so the
 * next trigger retries it; a failed release retires conn_id but retains the
 * BDA entry for retry.  Pending RAM counts still require a successful flush
 * before power loss/restart.  The internal checked flush lets restart callers
 * abort instead of discarding them.
 *
 * Threading rule (frozen): BTC task only, unlocked static state, no mutexes.
 *
 * NVS layout (full doc: tmp/compat-modules-nvs.md):
 *   namespace "pgp_life", key = 12 lowercase hex chars of the BDA,
 *   24-byte blob = 6 x u32 LE totals in lifetime_stat_t order.
 *   New namespace; legacy "storage" i16 stats are not read or migrated here.
 *
 * ---------------------------------------------------------------------------
 * Attribution — adapted reference definitions (BSD-2-Clause).
 *
 * The entry model, flush policy and query semantics are adapted from the
 * pgpemu reference firmware file lifetime_stats.h/.c, licensed under the
 * BSD 2-Clause License:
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

#define LIFETIME_TAG "lifetime_stats"

#define LIFETIME_NVS_NAMESPACE "pgp_life"
#define LIFETIME_BLOB_LEN (LIFETIME_STAT_COUNT * 4) /* 6 x u32 LE = 24 bytes */

typedef struct {
    bool used;
    /* PGP_CONN_ID_EMPTY marks a released entry retained only because its
     * last NVS flush failed.  It is re-keyed by BDA on the next connection. */
    uint16_t conn_id;
    uint8_t bda[PGP_BD_ADDR_LEN];
    uint32_t total[LIFETIME_STAT_COUNT];
    /* Wide enough that repeated failures cannot wrap pending work to zero. */
    uint32_t unflushed;
} lifetime_entry_t;

/* No mutex: the LED handler, the disconnect path and the Control Service
 * handlers all run on BTC_TASK. One entry per live connection at most, plus
 * released entries retained for a failed-flush retry. */
static lifetime_entry_t s_entries[PGP_MAX_SLOTS];

/* ---------------------------------------------------------------------------
 * NVS load/store of the 24-byte totals blob.
 * ------------------------------------------------------------------------- */

/* Returns true for a valid blob or a genuinely missing namespace/key.  A
 * read error or wrong-sized blob returns false with zeroed output so callers
 * do not mistake an unreadable existing total for an empty one and overwrite
 * it with a partial count. */
static bool load(const uint8_t *bda, uint32_t total[LIFETIME_STAT_COUNT]) {
    memset(total, 0, LIFETIME_STAT_COUNT * sizeof(total[0]));
    char key[POKECUBE_BDA_HEX_KEY_LEN];
    pokecube_bda_to_hex_key(key, bda);
    uint8_t blob[LIFETIME_BLOB_LEN];
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LIFETIME_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true; /* no namespace means no totals yet */
    }
    if (err != ESP_OK) {
        return false;
    }
    size_t len = sizeof(blob);
    err = nvs_get_blob(handle, key, blob, &len);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return true; /* no per-BDA record yet */
    }
    if (err != ESP_OK || len != sizeof(blob)) {
        return false;
    }
    for (int i = 0; i < LIFETIME_STAT_COUNT; i++) {
        total[i] = (uint32_t)blob[4 * i] | ((uint32_t)blob[4 * i + 1] << 8) |
                   ((uint32_t)blob[4 * i + 2] << 16) | ((uint32_t)blob[4 * i + 3] << 24);
    }
    return true;
}

static bool store(const uint8_t *bda, const uint32_t total[LIFETIME_STAT_COUNT]) {
    char key[POKECUBE_BDA_HEX_KEY_LEN];
    pokecube_bda_to_hex_key(key, bda);
    uint8_t blob[LIFETIME_BLOB_LEN];
    for (int i = 0; i < LIFETIME_STAT_COUNT; i++) {
        for (int b = 0; b < 4; b++) {
            blob[4 * i + b] = (uint8_t)(total[i] >> (8 * b));
        }
    }
    nvs_handle_t handle;
    if (nvs_open(LIFETIME_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_blob(handle, key, blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err == ESP_OK;
}

static void clear_ram_for_bda(const uint8_t *bda) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_entries[i].used && memcmp(s_entries[i].bda, bda, PGP_BD_ADDR_LEN) == 0) {
            s_entries[i].used = false;
            s_entries[i].conn_id = PGP_CONN_ID_EMPTY;
        }
    }
}

bool lifetime_stats_erase_for_bda(const uint8_t bda[PGP_BD_ADDR_LEN]) {
    char key[POKECUBE_BDA_HEX_KEY_LEN];
    pokecube_bda_to_hex_key(key, bda);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(LIFETIME_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        clear_ram_for_bda(bda);
        return true; /* no namespace means there is nothing to erase */
    }
    if (err != ESP_OK) {
        return false;
    }
    err = nvs_erase_key(handle, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        clear_ram_for_bda(bda); /* requested end state is already erased */
        return true;
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err != ESP_OK) {
        return false;
    }
    clear_ram_for_bda(bda);
    return true;
}

/* Boot/host re-init only: NVS is retained, while all conn_id-keyed RAM state
 * is discarded.  Callers flushing before a restart must do so before this. */
void lifetime_stats_init(void) {
    memset(s_entries, 0, sizeof(s_entries));
}

/* ---------------------------------------------------------------------------
 * RAM entry table.
 * ------------------------------------------------------------------------- */

static lifetime_entry_t *find_by_conn(uint16_t conn_id) {
    if (conn_id == PGP_CONN_ID_EMPTY) {
        return NULL;
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_entries[i].used && s_entries[i].conn_id == conn_id) {
            return &s_entries[i];
        }
    }
    return NULL;
}

static lifetime_entry_t *find_by_bda(const uint8_t *bda) {
    lifetime_entry_t *released = NULL;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (!s_entries[i].used || memcmp(s_entries[i].bda, bda, PGP_BD_ADDR_LEN) != 0) {
            continue;
        }
        if (s_entries[i].conn_id != PGP_CONN_ID_EMPTY) {
            return &s_entries[i]; /* prefer live state over a released retry */
        }
        if (released == NULL) {
            released = &s_entries[i];
        }
    }
    return released;
}

static lifetime_entry_t *find_released_by_bda(const uint8_t *bda) {
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (s_entries[i].used && s_entries[i].conn_id == PGP_CONN_ID_EMPTY &&
            memcmp(s_entries[i].bda, bda, PGP_BD_ADDR_LEN) == 0) {
            return &s_entries[i];
        }
    }
    return NULL;
}

static lifetime_entry_t *create(uint16_t conn_id) {
    static const uint8_t zero[PGP_BD_ADDR_LEN] = { 0 };
    pgp_slot_state_t *slot = profiles_get_slot(conn_id);
    if (slot == NULL || memcmp(slot->bda, zero, PGP_BD_ADDR_LEN) == 0 ||
        !known_devices_contains(slot->bda)) {
        return NULL; /* unknown connection or phone not in the known-devices index */
    }

    /* A disconnect whose flush failed retires conn_id but keeps the BDA's
     * cumulative total.  Adopt that entry instead of loading NVS underneath
     * it and losing or double-counting the pending events. */
    lifetime_entry_t *released = find_released_by_bda(slot->bda);
    if (released != NULL) {
        released->conn_id = conn_id;
        return released;
    }

    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (!s_entries[i].used) {
            uint32_t total[LIFETIME_STAT_COUNT];
            if (!load(slot->bda, total)) {
                ESP_LOGW(LIFETIME_TAG, "[%u] reading lifetime stats failed", (unsigned)conn_id);
                return NULL;
            }
            memset(&s_entries[i], 0, sizeof(s_entries[i]));
            s_entries[i].used = true;
            s_entries[i].conn_id = conn_id;
            memcpy(s_entries[i].bda, slot->bda, PGP_BD_ADDR_LEN);
            memcpy(s_entries[i].total, total, sizeof(total));
            return &s_entries[i];
        }
    }
    return NULL;
}

/* A failed write keeps the count pending, so the next trigger retries it. */
static bool flush(lifetime_entry_t *e) {
    if (!e->used || e->unflushed == 0) {
        return true;
    }
    if (store(e->bda, e->total)) {
        e->unflushed = 0;
        return true;
    }
    ESP_LOGW(LIFETIME_TAG, "[%u] writing lifetime stats failed", (unsigned)e->conn_id);
    return false;
}

/* ---------------------------------------------------------------------------
 * Frozen API.
 * ------------------------------------------------------------------------- */

void lifetime_stats_add(uint16_t conn_id, lifetime_stat_t kind) {
    if (kind >= LIFETIME_STAT_COUNT) {
        return;
    }
    lifetime_entry_t *e = find_by_conn(conn_id);
    if (e == NULL) {
        e = create(conn_id);
    }
    if (e == NULL) {
        return; /* unknown phone, full table, or an NVS read failure */
    }
    e->total[kind]++;
    if (e->unflushed < UINT32_MAX) {
        e->unflushed++;
    }
    if (e->unflushed >= LIFETIME_FLUSH_EVERY) {
        (void)flush(e);
    }
}

void lifetime_stats_release(uint16_t conn_id) {
    lifetime_entry_t *e = find_by_conn(conn_id);
    if (e == NULL) {
        return;
    }
    if (flush(e)) {
        e->used = false; /* conn_id values get reused only after persistence */
        e->conn_id = PGP_CONN_ID_EMPTY;
    } else {
        /* Retire the transport id but retain the BDA total for flush_all or
         * the next connection.  This avoids both data loss and conn_id reuse
         * inheriting a previous transport's pending entry. */
        e->conn_id = PGP_CONN_ID_EMPTY;
    }
}

bool lifetime_stats_flush_all_checked(void) {
    bool ok = true;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        lifetime_entry_t *e = &s_entries[i];
        if (!e->used) {
            continue;
        }
        if (!flush(e)) {
            ok = false;
        } else if (e->conn_id == PGP_CONN_ID_EMPTY) {
            e->used = false; /* released retry is now safely in NVS */
        }
    }
    return ok;
}

void lifetime_stats_flush_all(void) {
    (void)lifetime_stats_flush_all_checked();
}

void lifetime_stats_get(const uint8_t *bda,
    uint32_t total[LIFETIME_STAT_COUNT],
    uint16_t session[LIFETIME_STAT_COUNT],
    bool *connected) {
    memset(session, 0, LIFETIME_STAT_COUNT * sizeof(session[0]));
    lifetime_entry_t *e = find_by_bda(bda);
    if (e != NULL) {
        memcpy(total, e->total, LIFETIME_STAT_COUNT * sizeof(total[0]));
    } else if (!load(bda, total)) {
        ESP_LOGW(LIFETIME_TAG, "reading lifetime stats failed");
    }
    int idx = profiles_find_idx_by_bda(bda);
    *connected = idx >= 0;
    if (idx >= 0) {
        pgp_slot_state_t *slot = profiles_get_by_idx(idx);
        pgp_session_stats_t stats;
        if (slot != NULL && stats_get_for_conn(slot->conn_id, &stats)) {
            session[LIFETIME_CAUGHT] = stats.caught;
            session[LIFETIME_FLED] = stats.fled;
            session[LIFETIME_SPIN] = stats.spin;
            session[LIFETIME_BAG_FULL] = stats.bag_full;
            session[LIFETIME_BOX_FULL] = stats.box_full;
            session[LIFETIME_BALLS_EMPTY] = stats.balls_empty;
        }
    }
}

bool lifetime_stats_reset(const uint8_t *bda) {
    uint32_t zero[LIFETIME_STAT_COUNT] = { 0 };
    if (!store(bda, zero)) {
        return false; /* keep both NVS and RAM untouched on failure */
    }
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        lifetime_entry_t *e = &s_entries[i];
        if (e->used && memcmp(e->bda, bda, PGP_BD_ADDR_LEN) == 0) {
            memset(e->total, 0, sizeof(e->total));
            e->unflushed = 0;
            if (e->conn_id == PGP_CONN_ID_EMPTY) {
                e->used = false; /* no released pending state left to retry */
            }
        }
    }
    return true;
}
