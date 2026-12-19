/*
 * stats.c — session-counter queries (phase-B module).
 *
 * Implements the frozen stats_* API declared in profile_types.h: a small
 * conn_id-keyed table of session counters with query / clear / format entry
 * points. The increment entry points are profiles_increment_* in profiles.c;
 * they update the slot counters, then call the internal
 * stats_increment_for_conn() here (which creates the entry on demand, like
 * the reference get_conn_entry()) and forward the event to
 * lifetime_stats_add(). The frozen stats_* family itself never creates
 * entries.
 *
 * Threading rule (frozen): BTC task only, unlocked static state, no mutexes.
 * This module persists nothing and deliberately has no NVS dependency:
 * session counters live in RAM only and reset on disconnect/reboot.  The
 * separate lifetime_stats.c module owns the persistent per-BDA u32 totals.
 *
 * ---------------------------------------------------------------------------
 * Attribution — adapted reference definitions (BSD-2-Clause).
 *
 * The table semantics and the runtime text format are adapted from the
 * pgpemu reference firmware file stats.h/.c, licensed under the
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

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define STATS_TAG "stats"

typedef struct {
    uint16_t conn_id;
    pgp_session_stats_t stats;
} stats_entry_t;

/* No mutex: the increment, disconnect and Control Service paths all run on
 * BTC_TASK. At most one entry per live connection, so PGP_MAX_SLOTS entries
 * always suffice. */
static stats_entry_t s_entries[PGP_MAX_SLOTS];
static size_t s_len = 0;

static stats_entry_t *find_entry(uint16_t conn_id) {
    for (size_t i = 0; i < s_len; i++) {
        if (s_entries[i].conn_id == conn_id) {
            return &s_entries[i];
        }
    }
    return NULL;
}

void stats_increment_for_conn(uint16_t conn_id, lifetime_stat_t kind) {
    stats_entry_t *e = find_entry(conn_id);
    if (e == NULL) {
        if (s_len >= PGP_MAX_SLOTS) {
            ESP_LOGE(STATS_TAG, "no entry for conn_id %u and table full", (unsigned)conn_id);
            return;
        }
        e = &s_entries[s_len];
        s_len++;
        memset(e, 0, sizeof(*e));
        e->conn_id = conn_id;
        ESP_LOGI(STATS_TAG, "new entry for conn_id %u, current len %u", (unsigned)conn_id, (unsigned)s_len);
    }
    switch (kind) {
    case LIFETIME_CAUGHT:
        e->stats.caught++;
        break;
    case LIFETIME_FLED:
        e->stats.fled++;
        break;
    case LIFETIME_SPIN:
        e->stats.spin++;
        break;
    case LIFETIME_BAG_FULL:
        e->stats.bag_full++;
        break;
    case LIFETIME_BOX_FULL:
        e->stats.box_full++;
        break;
    case LIFETIME_BALLS_EMPTY:
        e->stats.balls_empty++;
        break;
    default:
        break;
    }
}

void stats_clear_all(void) {
    s_len = 0;
}

bool stats_get_for_conn(uint16_t conn_id, pgp_session_stats_t *out) {
    stats_entry_t *e = find_entry(conn_id);
    if (e == NULL) {
        return false; /* never creates a new entry */
    }
    *out = e->stats;
    return true;
}

void stats_sum_active_sessions(pokecube_session_totals_t *out) {
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    for (size_t i = 0; i < s_len; i++) {
        out->caught += s_entries[i].stats.caught;
        out->fled += s_entries[i].stats.fled;
        out->spin += s_entries[i].stats.spin;
        out->bag_full += s_entries[i].stats.bag_full;
        out->box_full += s_entries[i].stats.box_full;
        out->balls_empty += s_entries[i].stats.balls_empty;
    }
}

void stats_clear_for_conn(uint16_t conn_id) {
    for (size_t i = 0; i < s_len; i++) {
        if (s_entries[i].conn_id == conn_id) {
            s_entries[i] = s_entries[s_len - 1];
            s_len--;
            return;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Runtime text formatting (reference stats_format_runtime semantics).
 * ------------------------------------------------------------------------- */

typedef struct {
    char *buf;
    size_t cap;
    size_t len; /* bytes stored, excluding the NUL terminator */
} format_writer_t;

static void writer_appendf(format_writer_t *w, const char *fmt, ...) {
    if (w->cap == 0 || w->len >= w->cap - 1) {
        return; /* buffer full: drop the rest, keep the NUL terminator */
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(w->buf + w->len, w->cap - w->len, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= w->cap - w->len) {
        w->len = w->cap - 1; /* truncated; vsnprintf already NUL-terminated */
    } else {
        w->len += (size_t)n;
    }
}

size_t stats_format_runtime(char *buf, size_t buf_len) {
    if (buf == NULL || buf_len == 0) {
        return 0;
    }
    buf[0] = '\0';
    if (s_len == 0) {
        return 0; /* no entries */
    }
    format_writer_t w = { buf, buf_len, 0 };
    for (size_t i = 0; i < s_len; i++) {
        writer_appendf(&w,
            "---STATS---\n"
            "Connection %d:\n"
            "- Caught: %d\n"
            "- Fled: %d\n"
            "- Spin: %d\n"
            "- Bag full: %d\n"
            "- Box full: %d\n"
            "- Balls empty: %d\n",
            (int)s_entries[i].conn_id,
            (int)s_entries[i].stats.caught,
            (int)s_entries[i].stats.fled,
            (int)s_entries[i].stats.spin,
            (int)s_entries[i].stats.bag_full,
            (int)s_entries[i].stats.box_full,
            (int)s_entries[i].stats.balls_empty);
    }
    return w.len;
}
