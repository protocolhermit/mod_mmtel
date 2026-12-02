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

#ifndef MM_NA_DB_H
#define MM_NA_DB_H
#include <switch.h>
#include "mm_na_match.h"
#include "mm_na_scope.h"

/* Each buffer is its schema column's width PLUS ONE.
 *
 * copy_field() uses switch_copy_string(dst, src, sizeof(dst)), which stores at
 * most sizeof-1 characters plus the terminator. Sizing a buffer at exactly the
 * column width therefore drops the last byte of a full-width value, silently.
 * That matters most for the regex columns: truncating "^3GPP-E-UTRAN-FDD$" to
 * "^3GPP-E-UTRAN-FDD" removes the anchor and leaves a pattern that still
 * compiles and matches as a prefix -- a misroute, not a load failure.
 *
 * Keep the +1 here rather than at the field declarations, so the rule lives in
 * one place and a field added later cannot forget it.
 */
#define MM_NA_NAME 65    /* VARCHAR(64)  */
#define MM_NA_PAT  129   /* VARCHAR(128) */
#define MM_NA_EXPR 257   /* VARCHAR(256) */
#define MM_NA_VAL  256   /* VARCHAR(255) */

/* Flat row images, one struct per table. Loaded verbatim from SQL and handed
 * to mm_na_index_build(); nothing here interprets them. All arrays are
 * allocated from the caller's pool, so freeing is destroying the pool. */

typedef struct {
	int64_t id;
	char    name[MM_NA_NAME];
	int64_t plan_id;
} mm_na_row_dnset_t;

typedef struct {
	int64_t id;
	int64_t dn_set_id;
	int     match_type;                /* MM_NA_EXACT | PREFIX | RANGE | REGEX */
	char    pattern[MM_NA_PAT];
	char    range_start[24];
	char    range_end[24];
	int     priority;
	int     specificity;
	int     rewrite_mode;              /* 0 none, 1 literal, 2 regex-substitute */
	char    rewrite_tpl[MM_NA_PAT];
	char    category[MM_NA_NAME];
	char    tags[MM_NA_VAL];
} mm_na_row_entry_t;

typedef struct {
	int64_t entry_id;
	char    akey[MM_NA_NAME];
	char    avalue[MM_NA_VAL];
} mm_na_row_attr_t;

typedef struct {
	int64_t id;
	char    name[MM_NA_NAME];
	int64_t fallback_plan_id;          /* 0 = none */
	int     has_fallback;
} mm_na_row_plan_t;

typedef struct {
	int64_t id;
	int64_t plan_id;
	int     direction;                 /* 0 both, 1 calling, 2 called */
	int     match_mode;                /* 1 full, 2 regex, 3 regex-substitute */
	char    match_expr[MM_NA_EXPR];
	char    replace_tpl[MM_NA_EXPR];
	char    category[MM_NA_NAME];
	int     priority;
	int     seq;
} mm_na_row_planrule_t;

typedef struct {
	int64_t id;
	char    access_type_re[MM_NA_PAT]; /* empty = any */
	char    param[MM_NA_NAME];
	char    match_re[MM_NA_EXPR];
	char    token_tpl[MM_NA_NAME];
	int     priority;
} mm_na_row_pani_t;

typedef struct {
	int64_t id;
	char    call_source_re[MM_NA_PAT]; /* empty = any */
	char    token_re[MM_NA_PAT];       /* empty = any */
	char    location[MM_NA_NAME];
	int     priority;
} mm_na_row_locrule_t;

typedef struct {
	int64_t id;
	char    location[MM_NA_NAME];
	int64_t dn_set_id;
} mm_na_row_locmap_t;

typedef struct {
	int64_t               revision;
	int64_t               default_dn_set_id;   /* 0 = none */
	int64_t               global_plan_id;

	mm_na_row_dnset_t    *dnsets;     uint32_t dnset_count;
	mm_na_row_entry_t    *entries;    uint32_t entry_count;
	mm_na_row_attr_t     *attrs;      uint32_t attr_count;
	mm_na_row_plan_t     *plans;      uint32_t plan_count;
	mm_na_row_planrule_t *planrules;  uint32_t planrule_count;
	mm_na_row_pani_t     *panis;      uint32_t pani_count;
	mm_na_row_locrule_t  *locrules;   uint32_t locrule_count;
	mm_na_row_locmap_t   *locmaps;    uint32_t locmap_count;
} mm_na_rows_t;

/* Load every enabled row from dsn into a freshly allocated mm_na_rows_t.
 *
 * dnsets/dnset_count restrict which dn-sets' na_dn_entry and na_dn_entry_attr
 * rows are read; pass NULL/0 for all of them. Every other table is small and is
 * always loaded in full -- the filter exists for the one table that is not.
 *
 * On failure returns SWITCH_STATUS_FALSE with a human-readable errbuf and
 * leaves *out untouched, so the caller keeps its previous index (fail-closed). */
switch_status_t mm_na_db_load(const char *dsn, switch_memory_pool_t *pool,
                              const char *const *dnsets, uint32_t dnset_count,
                              mm_na_rows_t **out, char *errbuf, size_t errlen);

/* Read na_config.revision only. This runs on the sync thread every poll
 * interval, so it deliberately does not touch any other table. */
switch_status_t mm_na_db_revision(const char *dsn, int64_t *out,
                                  char *errbuf, size_t errlen);

/* Fold every na_change_log row newer than `since` into *out.
 *
 * The log is a hint about granularity, never the source of truth for content.
 * Two conditions force a full rebuild regardless of what the rows say:
 *   - the log is empty, or its oldest surviving revision is already newer than
 *     `since` -- retention pruned past this node and the deltas it needed are
 *     gone;
 *   - anything mm_na_scope_add() refuses to narrow.
 * Callers must therefore always check mm_na_scope_is_full() first. */
switch_status_t mm_na_db_changes(const char *dsn, int64_t since,
                                 mm_na_scope_set_t *out,
                                 char *errbuf, size_t errlen);

#endif
