/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
 * Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef MM_NA_SCOPE_H
#define MM_NA_SCOPE_H
#include <stdint.h>

/* The set of things a batch of na_change_log rows made dirty.
 *
 * Pure C, no allocation, no FreeSWITCH: the sync thread fills one of these on
 * its stack from a SQL result and hands it to the rebuild. Every decision that
 * could quietly skip a change lives here, which is why it is separately
 * testable. No FreeSWITCH headers -- the unit test compiles this standalone. */

/* Distinct dn-sets tracked before giving up and rebuilding everything. Past
 * this many, a full rebuild is cheaper than the bookkeeping. */
#define MM_NA_SCOPE_MAX    64
#define MM_NA_SCOPE_KEYLEN 65    /* na_dn_set.name is VARCHAR(64), plus the NUL */

typedef struct {
	int     full;                                          /* 1 = rebuild everything */
	int     count;
	char    keys[MM_NA_SCOPE_MAX][MM_NA_SCOPE_KEYLEN];
	int64_t high;                                          /* highest revision seen */
} mm_na_scope_set_t;

void mm_na_scope_reset(mm_na_scope_set_t *s);

/* Fold one na_change_log row in. scope is the row's scope column and key its
 * scope_key (NULL or "" when the row is global).
 *
 * FAIL SAFE, NOT FAIL QUIET: only a "dnset" row carrying a usable name can be
 * narrowed. Everything else -- "plan", "location", "all", a NULL key, a key
 * too long to be a real dn-set name, an unrecognised scope from a newer
 * provisioning system, or more distinct dn-sets than we track -- promotes the
 * whole set to a full rebuild. Promotion is one-way. The cost of over-
 * rebuilding is CPU; the cost of under-rebuilding is a misroute. */
void mm_na_scope_add(mm_na_scope_set_t *s, const char *scope, const char *key,
                     int64_t revision);

int         mm_na_scope_is_full(const mm_na_scope_set_t *s);
int         mm_na_scope_count(const mm_na_scope_set_t *s);
/* Dn-set name at index i, in insertion order, or "" when i is out of range. */
const char *mm_na_scope_name(const mm_na_scope_set_t *s, int i);
/* Highest revision folded in: the watermark to advance to once the rebuild
 * that consumed this set has been published. */
int64_t     mm_na_scope_high(const mm_na_scope_set_t *s);

#endif
