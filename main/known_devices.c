/*
 * known_devices.c — persistent known-device index (phase-B module).
 *
 * Implements the frozen known_devices_* API declared in profile_types.h: a
 * 15-record (PGP_KNOWN_DEVICES_MAX) least-recently-seen index with 27-byte
 * wire records, rename and forget. "Connected" state comes from the profile
 * slots (profiles_find_idx_by_bda), keeping every cross-module call inside
 * the phase-B file set. Connected flags are never stored in NVS. RAM-only
 * dirty bits retry failed writes; forget/eviction persist the index before
 * destructive cleanup and make a best-effort index rollback on failure.
 *
 * Threading rule (frozen): BTC task only, unlocked static state, no mutexes.
 *
 * NVS layout (full doc: tmp/compat-modules-nvs.md):
 *   namespace "pgp_known", keys "k00".."k14", 26-byte blob per record:
 *   bda[6] | seq u32 LE | name[16]. An all-zero bda marks a free record.
 *
 * ---------------------------------------------------------------------------
 * Attribution — adapted reference definitions (BSD-2-Clause).
 *
 * This module is adapted from the pgpemu reference firmware file
 * known_devices.h/.c, licensed under the BSD 2-Clause License:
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

#include "esp_gap_ble_api.h"
#include "esp_log.h"
#include "nvs.h"

#include <string.h>

#define KNOWN_DEVICES_TAG "known_devices"

#define KNOWN_DEVICES_NVS_NAMESPACE "pgp_known"
#define KNOWN_DEVICES_BLOB_LEN 26 /* bda[6] | seq u32 LE | name[16] */

typedef struct {
    uint8_t bda[PGP_BD_ADDR_LEN]; /* all zero: free record */
    uint32_t seq;
    char name[PGP_DEVICE_NAME_LEN];
    /* RAM-only: a failed write remains retryable; never serialized. */
    bool dirty;
} known_record_t;

/* No mutex: touch and the Control Service handlers both run on BTC_TASK. */
static known_record_t s_table[PGP_KNOWN_DEVICES_MAX];

/* The flags byte keeps the profile index in 2 bits (bits 1-2). */
_Static_assert(PGP_MAX_SLOTS <= 4, "profile index no longer fits flags bits 1-2");

static bool is_free(const known_record_t *r) {
    static const uint8_t zero[PGP_BD_ADDR_LEN] = { 0 };
    return memcmp(r->bda, zero, PGP_BD_ADDR_LEN) == 0;
}

static int find(const uint8_t *bda) {
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        if (!is_free(&s_table[i]) && memcmp(s_table[i].bda, bda, PGP_BD_ADDR_LEN) == 0) {
            return i;
        }
    }
    return -1;
}

static bool is_connected(const known_record_t *r) {
    return profiles_find_idx_by_bda(r->bda) >= 0;
}

static uint32_t highest_seq(void) {
    uint32_t top = 0;
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        if (!is_free(&s_table[i]) && s_table[i].seq > top) {
            top = s_table[i].seq;
        }
    }
    return top;
}

static void put_u32_le(uint8_t *out, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(v >> (8 * i));
    }
}

static void make_key(char key[4], int i) {
    key[0] = 'k';
    key[1] = (char)('0' + i / 10);
    key[2] = (char)('0' + i % 10);
    key[3] = '\0';
}

static bool save_record(int i, const known_record_t *record) {
    uint8_t blob[KNOWN_DEVICES_BLOB_LEN];
    memcpy(blob, record->bda, PGP_BD_ADDR_LEN);
    put_u32_le(blob + 6, record->seq);
    memcpy(blob + 10, record->name, PGP_DEVICE_NAME_LEN);

    char key[4];
    make_key(key, i);
    nvs_handle_t handle;
    if (nvs_open(KNOWN_DEVICES_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_blob(handle, key, blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err == ESP_OK;
}

static bool save_slot(int i) {
    bool ok = save_record(i, &s_table[i]);
    s_table[i].dirty = !ok;
    return ok;
}

void known_devices_init(void) {
    memset(s_table, 0, sizeof(s_table));
    nvs_handle_t handle;
    if (nvs_open(KNOWN_DEVICES_NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return; /* namespace missing: index reads as empty */
    }
    int loaded = 0;
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        char key[4];
        uint8_t blob[KNOWN_DEVICES_BLOB_LEN];
        make_key(key, i);
        size_t len = sizeof(blob);
        if (nvs_get_blob(handle, key, blob, &len) != ESP_OK || len != sizeof(blob)) {
            continue;
        }
        memcpy(s_table[i].bda, blob, PGP_BD_ADDR_LEN);
        s_table[i].seq = (uint32_t)blob[6] | ((uint32_t)blob[7] << 8) |
                         ((uint32_t)blob[8] << 16) | ((uint32_t)blob[9] << 24);
        memcpy(s_table[i].name, blob + 10, PGP_DEVICE_NAME_LEN);
        s_table[i].name[PGP_DEVICE_NAME_LEN - 1] = '\0';
        s_table[i].dirty = false;
        loaded += !is_free(&s_table[i]) ? 1 : 0;
    }
    nvs_close(handle);
    ESP_LOGI(KNOWN_DEVICES_TAG, "known devices: loaded %d", loaded);
}

/* Lowest seq among the records that are not connected; -1 when every record
 * is connected. Free records are skipped (touch only evicts when full). */
static int eviction_victim(void) {
    int victim = -1;
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        if (!is_free(&s_table[i]) && !is_connected(&s_table[i]) &&
            (victim < 0 || s_table[i].seq < s_table[victim].seq)) {
            victim = i;
        }
    }
    return victim;
}

static int find_free(void) {
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        if (is_free(&s_table[i])) {
            return i;
        }
    }
    return -1;
}

/* Weak default: the per-BDA session key material belongs to the phase-C
 * handshake state (main/pgpemu.c), which overrides this hook. See
 * pokecube_modules_internal.h. */
__attribute__((weak)) bool pokecube_erase_session_keys(const uint8_t bda[PGP_BD_ADDR_LEN]) {
    (void)bda;
    return true;
}

/* Erases everything the index owns for the address: session keys (phase-C
 * hook), persisted settings, lifetime totals and the BLE bond.  Run the hook
 * first because it also rejects live handshake state; a rejection then leaves
 * the other records untouched.  Stop at the first later failure so a retry
 * does not compound partial erasure.  Separate NVS namespaces still do not
 * form an atomic transaction. */
static bool erase_device(const uint8_t *bda) {
    if (!pokecube_erase_session_keys(bda)) {
        return false; /* live-link/key rejection: touch nothing else */
    }
    if (!profiles_erase_settings_for_bda(bda)) {
        return false;
    }
    if (!lifetime_stats_erase_for_bda(bda)) {
        return false;
    }
    uint8_t addr[PGP_BD_ADDR_LEN];
    memcpy(addr, bda, PGP_BD_ADDR_LEN);
    (void)esp_ble_remove_bond_device(addr); /* bond removal remains best-effort */
    return true;
}

void known_devices_touch(const uint8_t *bda) {
    static const uint8_t zero[PGP_BD_ADDR_LEN] = { 0 };
    if (memcmp(bda, zero, PGP_BD_ADDR_LEN) == 0) {
        return; /* never index the all-zero address */
    }
    uint32_t top = highest_seq();
    int i = find(bda);
    if (i >= 0 && s_table[i].seq == top && top != 0) {
        if (s_table[i].dirty) {
            /* A failed new-record/rename/seq write must not be hidden by the
             * most-recent fast path.  Retry the exact RAM record first. */
            if (!save_slot(i)) {
                ESP_LOGW(KNOWN_DEVICES_TAG, "retrying record %d failed", i);
            }
        }
        return; /* already the most recently seen record */
    }
    if (top == UINT32_MAX) {
        /* Do not wrap the frozen u32 LRU sequence to zero and invert order. */
        ESP_LOGW(KNOWN_DEVICES_TAG, "known-device sequence exhausted; touch ignored");
        return;
    }

    bool is_new = (i < 0);
    if (i < 0) {
        i = find_free();
        if (i < 0) {
            i = eviction_victim();
            if (i < 0) {
                ESP_LOGW(KNOWN_DEVICES_TAG, "index full and every record connected, not indexed");
                return;
            }
            ESP_LOGI(KNOWN_DEVICES_TAG, "evicting least recently seen record %d", i);

            /* Persist the replacement before destroying the victim's data.
             * Keep the old RAM record visible while hooks run; if either step
             * fails, restore/retain that old index record. */
            known_record_t old = s_table[i];
            known_record_t replacement;
            memset(&replacement, 0, sizeof(replacement));
            memcpy(replacement.bda, bda, PGP_BD_ADDR_LEN);
            replacement.seq = top + 1;
            if (!save_record(i, &replacement)) {
                s_table[i].dirty = true; /* old record may need restoration */
                ESP_LOGW(KNOWN_DEVICES_TAG, "saving eviction record %d failed", i);
                return;
            }
            if (!erase_device(old.bda)) {
                ESP_LOGW(KNOWN_DEVICES_TAG, "erasing the evicted record's data failed");
                s_table[i] = old;
                s_table[i].dirty = true;
                if (!save_slot(i)) {
                    ESP_LOGW(KNOWN_DEVICES_TAG, "restoring record %d failed", i);
                }
                return;
            }
            s_table[i] = replacement;
            return;
        }
    }

    known_record_t candidate = s_table[i];
    if (is_new) {
        memset(&candidate, 0, sizeof(candidate));
        memcpy(candidate.bda, bda, PGP_BD_ADDR_LEN);
    }
    candidate.seq = top + 1;
    candidate.dirty = true;
    s_table[i] = candidate;
    if (!save_slot(i)) {
        /* Keep the RAM value applied, but dirty so a later touch retries it. */
        ESP_LOGW(KNOWN_DEVICES_TAG, "saving record %d failed", i);
    }
}

bool known_devices_contains(const uint8_t *bda) {
    return find(bda) >= 0;
}

known_devices_result_t known_devices_list(uint8_t *buf, size_t cap, size_t *out_len) {
    if (cap < PGP_KNOWN_DEVICES_LIST_MAX_LEN) {
        return KNOWN_DEVICES_INTERNAL;
    }
    /* Insertion sort of the occupied records by seq, highest first. */
    int order[PGP_KNOWN_DEVICES_MAX];
    int count = 0;
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        if (is_free(&s_table[i])) {
            continue;
        }
        int k = count++;
        for (; k > 0 && s_table[order[k - 1]].seq < s_table[i].seq; k--) {
            order[k] = order[k - 1];
        }
        order[k] = i;
    }
    buf[0] = (uint8_t)count;
    uint8_t *out = buf + 1;
    for (int k = 0; k < count; k++, out += PGP_KNOWN_DEVICE_WIRE_LEN) {
        const known_record_t *r = &s_table[order[k]];
        memcpy(out, r->bda, PGP_BD_ADDR_LEN);
        put_u32_le(out + 6, r->seq);
        int slot = profiles_find_idx_by_bda(r->bda);
        out[10] = slot >= 0
                      ? (uint8_t)(PGP_KNOWN_FLAG_CONNECTED | (slot << PGP_KNOWN_FLAG_SLOT_SHIFT))
                      : 0;
        memcpy(out + 11, r->name, PGP_DEVICE_NAME_LEN);
    }
    *out_len = (size_t)(out - buf);
    return KNOWN_DEVICES_OK;
}

known_devices_result_t known_devices_rename(const uint8_t *bda, const char *name, size_t len) {
    int i = find(bda);
    if (i < 0) {
        return KNOWN_DEVICES_NOT_FOUND;
    }
    if (len >= PGP_DEVICE_NAME_LEN) {
        len = PGP_DEVICE_NAME_LEN - 1;
    }
    known_record_t candidate = s_table[i];
    memset(candidate.name, 0, PGP_DEVICE_NAME_LEN);
    if (name != NULL && len > 0) {
        memcpy(candidate.name, name, len);
    }
    /* Note: the printable-ASCII validation (0x20..0x7E) is enforced by the
     * Control Service layer, as in the reference pgp_control.c; this function
     * only stores at most PGP_DEVICE_NAME_LEN - 1 bytes. */
    if (!candidate.dirty && memcmp(candidate.name, s_table[i].name, PGP_DEVICE_NAME_LEN) == 0) {
        return KNOWN_DEVICES_OK; /* no identical NVS write */
    }
    candidate.dirty = true;
    s_table[i] = candidate; /* RAM stays applied if the write fails */
    return save_slot(i) ? KNOWN_DEVICES_OK : KNOWN_DEVICES_INTERNAL;
}

known_devices_result_t known_devices_forget(const uint8_t *bda) {
    int i = find(bda);
    if (i < 0) {
        return KNOWN_DEVICES_NOT_FOUND;
    }
    if (is_connected(&s_table[i])) {
        return KNOWN_DEVICES_BUSY;
    }

    known_record_t old = s_table[i];
    known_record_t cleared;
    memset(&cleared, 0, sizeof(cleared));
    /* Clear the index in NVS first.  If this write fails, no associated
     * settings, totals, keys, or bond have been touched and the old record
     * remains.  Keep the old RAM record visible while erase hooks run. */
    if (!save_record(i, &cleared)) {
        s_table[i].dirty = true;
        return KNOWN_DEVICES_INTERNAL;
    }
    if (!erase_device(old.bda)) {
        /* Best-effort rollback of the index on a partial erase failure.  The
         * dirty flag retains a retry if the rollback write itself fails. */
        s_table[i] = old;
        s_table[i].dirty = true;
        if (!save_slot(i)) {
            ESP_LOGW(KNOWN_DEVICES_TAG, "restoring forgotten record %d failed", i);
        }
        return KNOWN_DEVICES_INTERNAL;
    }
    s_table[i] = cleared;
    ESP_LOGI(KNOWN_DEVICES_TAG, "forgot record %d", i);
    return KNOWN_DEVICES_OK;
}
