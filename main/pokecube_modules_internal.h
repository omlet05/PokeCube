/*
 * pokecube_modules_internal.h — private cross-module helpers for the phase-B
 * modules (profiles.c, stats.c, lifetime_stats.c, known_devices.c).
 *
 * NOT part of the frozen API: everything declared here is internal to the
 * phase-B file set. Nothing in this header redefines a type, constant or
 * prototype already frozen in profile_types.h. Full NVS layout documentation
 * and migration notes live in tmp/compat-modules-nvs.md.
 *
 * Threading rule (frozen): every function runs on the BTC task and shares
 * unlocked static state — no internal mutexes.
 *
 * ---------------------------------------------------------------------------
 * Attribution — adapted reference definitions (BSD-2-Clause).
 *
 * The module decomposition and helper semantics are adapted from the pgpemu
 * reference firmware files pgp_handshake_multi.h/.c, known_devices.h/.c,
 * stats.h/.c, lifetime_stats.h/.c and settings.h, licensed under the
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
 *
 * NVS layout chosen by phase B (wire formats are frozen; storage keys are
 * this module set's documented choice — see tmp/compat-owner-plan.md §5.4):
 *
 *   namespace "pgp_known" (known_devices.c)
 *     keys   "k00".."k14" — one per index record, 15 max.
 *     blob   26 bytes = bda[6] | seq u32 LE | name[16] (NUL-padded).
 *            An all-zero bda marks a free record.
 *
 *   namespace "pgp_dev" (profiles.c)
 *     key    12 lowercase hex chars of the BDA, bda[0] first (e.g. "aabbccddee01").
 *     blob   2 bytes = { autospin u8 (0/1), catch_mode u8 (pgp_catch_mode_t) }.
 *
 *   namespace "pgp_life" (lifetime_stats.c)
 *     key    12 lowercase hex chars of the BDA, bda[0] first.
 *     blob   24 bytes = 6 x u32 LE lifetime totals in lifetime_stat_t order
 *            (caught, fled, spin, bag_full, box_full, balls_empty).
 *
 * These namespaces are new; they do not collide with the legacy "ctrl"
 * (control.c global settings blob) or "storage" (pgpemu.c i16 stats)
 * namespaces. Migrating legacy persisted data is integrator/phase-C scope;
 * phase B does not read or write the legacy keys.
 */

#ifndef POKECUBE_MODULES_INTERNAL_H
#define POKECUBE_MODULES_INTERNAL_H

#include "profile_types.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Length of the hex BDA key string including the NUL terminator
 * (6 bytes -> 12 hex chars + NUL). NVS keys allow up to 15 chars. */
#define POKECUBE_BDA_HEX_KEY_LEN 13

/* Formats the BDA as 12 lowercase hex chars (bda[0] first) plus NUL.
 * Shared by profiles.c (settings key) and lifetime_stats.c (totals key) so
 * both modules always address the same per-BDA record. */
static inline void pokecube_bda_to_hex_key(char out[POKECUBE_BDA_HEX_KEY_LEN], const uint8_t bda[PGP_BD_ADDR_LEN]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < PGP_BD_ADDR_LEN; i++) {
        out[2 * i] = hex[bda[i] >> 4];
        out[2 * i + 1] = hex[bda[i] & 0x0F];
    }
    out[2 * PGP_BD_ADDR_LEN] = '\0';
}

/* ---------------------------------------------------------------------------
 * profiles.c internal helpers.
 * ------------------------------------------------------------------------- */

/* Index of the occupied slot whose BDA matches, or -1 when the address is not
 * connected. Used by known_devices.c (connected flag / eviction / forget busy
 * check) and lifetime_stats.c (connected flag). */
int profiles_find_idx_by_bda(const uint8_t bda[PGP_BD_ADDR_LEN]);

/* Erases the persisted per-BDA settings record ("pgp_dev"). True on success
 * and when no record existed (nothing to erase); false on an NVS failure.
 * Used by known_devices.c forget/evict cleanup. */
bool profiles_erase_settings_for_bda(const uint8_t bda[PGP_BD_ADDR_LEN]);

/* Checked toggle variants for the Control service.  They have the same new
 * value/-1 return convention as the frozen public toggles, and additionally
 * report whether the NVS write succeeded through persist_ok (when non-NULL).
 * This keeps persistence failures visible without changing the frozen API. */
int profiles_toggle_autospin_checked(int idx, bool *persist_ok);
int profiles_toggle_autocatch_checked(int idx, bool *persist_ok);

/* ---------------------------------------------------------------------------
 * stats.c internal helpers.
 * ------------------------------------------------------------------------- */

/* Adds one session event to conn_id's stats entry, creating the entry on
 * demand like the reference get_conn_entry(). Called only by
 * profiles_increment_* after the matching slot counter was updated; the
 * frozen stats_* family itself never creates entries. */
void stats_increment_for_conn(uint16_t conn_id, lifetime_stat_t kind);

/* Drops every stats entry. Internal reset helper for profiles_init() and
 * profiles_forget_all(); not part of the frozen API. */
void stats_clear_all(void);

/* Wide totals for the on-device Home/Lock screens. Each field is the sum of
 * the current per-connection u16 session counters, so four slots cannot
 * overflow the accumulator. This does not alter the frozen wire structs. */
typedef struct {
    uint32_t caught;
    uint32_t fled;
    uint32_t spin;
    uint32_t bag_full;
    uint32_t box_full;
    uint32_t balls_empty;
} pokecube_session_totals_t;

/* Sums every current stats entry, exactly the same per-connection session
 * source used by Companion. Entries are removed on disconnect and all are
 * cleared on reboot, so the result is zero when no phone remains. BTC only. */
void stats_sum_active_sessions(pokecube_session_totals_t *out);

/* ---------------------------------------------------------------------------
 * lifetime_stats.c internal helpers.
 * ------------------------------------------------------------------------- */

/* Clears only the conn_id-keyed RAM entries during boot/host re-init.  NVS is
 * deliberately untouched.  Call lifetime_stats_flush_all() before a restart
 * when pending totals must survive; profiles_init() calls this after its slot
 * reset so a re-init cannot reuse stale conn_id state. */
void lifetime_stats_init(void);

/* Same flush policy as the frozen void lifetime_stats_flush_all(), but returns
 * false if any pending NVS write failed.  Restart callers can use this internal
 * checked form to avoid discarding pending totals; the public API is unchanged. */
bool lifetime_stats_flush_all_checked(void);

/* Erases the persisted per-BDA lifetime totals ("pgp_life") and drops any RAM
 * entry for the address. True on success and when no record existed; false on
 * an NVS failure. Used by known_devices.c forget/evict cleanup. */
bool lifetime_stats_erase_for_bda(const uint8_t bda[PGP_BD_ADDR_LEN]);

/* ---------------------------------------------------------------------------
 * Session-key erasure hook (owned by phase C, defaulted here).
 * ------------------------------------------------------------------------- */

/* Called by known_devices.c when a device is forgotten or evicted, after the
 * settings and lifetime-totals erase. The per-BDA session key material lives
 * in the phase-C handshake state (main/pgpemu.c), which is outside the
 * phase-B file set, so known_devices.c provides a WEAK default that simply
 * returns true; phase C overrides it with a strong definition that erases the
 * address's session keys and returns false on failure. A false return makes
 * known_devices_forget() fail with KNOWN_DEVICES_INTERNAL and keep the record
 * (reference erase-failure semantics). */
bool pokecube_erase_session_keys(const uint8_t bda[PGP_BD_ADDR_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* POKECUBE_MODULES_INTERNAL_H */
