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

#ifndef MM_ANALYSIS_H
#define MM_ANALYSIS_H
#include <switch.h>
#include "mm_na_index.h"

#define MM_TOK 64
#define MM_NUM 64

/* Metadata is copied out of the index rather than pointed into it: the sync
 * thread can retire the snapshot that produced a result while the session
 * thread is still holding it. Eight attributes covers every provisioned use;
 * anything beyond that is truncated with a warning rather than reallocated on
 * the call path. Two of these live on the stack in mmtel_inbound_function,
 * which is ~5 KB -- fine for an FS session thread, and worth it to make the
 * result self-contained. */
#define MM_NA_ATTR_MAX 8

typedef struct {
	char akey[MM_NA_NAME];
	char avalue[MM_NA_VAL];
} mm_na_attr_kv_t;

typedef struct {
	char number[MM_NUM];      /* normalized output */
	char digits[MM_NUM];      /* pre-parsed input digits (the original dialled DN) */
	char lrn[MM_NUM];         /* routing number from ;rn=, "" if absent */
	int npdi;
	char location[MM_TOK];    /* resolved user-location, "" if none */
	char dn_set[MM_TOK];
	int member;
	char plan[MM_TOK];        /* the plan that produced the match, or the last tried */
	int rule_index;           /* matched rule index within that plan, -1 = none */
	char category[MM_TOK];    /* "unknown" if no rule assigned one */

	/* Winning DN entry, for channel-variable injection. entry_id is 0 when
	 * nothing matched. */
	int64_t             entry_id;
	int                 entry_priority;
	int                 entry_match_type;
	char                tags[256];
	mm_na_attr_kv_t     attrs[MM_NA_ATTR_MAX];
	uint32_t            attr_count;
} mm_analysis_result_t;

typedef struct mm_analysis mm_analysis_t;

/* Load from dsn and build the index. Fail-closed: on error *out is untouched. */
switch_status_t mm_analysis_build(const char *dsn, switch_memory_pool_t *pool,
                                  mm_analysis_t **out, char *errbuf, size_t errlen);
switch_status_t mm_analysis_run(mm_analysis_t *an, const char *input, int is_called,
                                const char *call_source, const char *pani,
                                mm_analysis_result_t *res);
void mm_analysis_status(mm_analysis_t *an, switch_stream_handle_t *stream);
void mm_analysis_destroy(mm_analysis_t *an);

/* Rebuild the whole index from dsn and swap it in. Pass NULL for dsn to reuse
 * the one mm_analysis_build() was given. Fail-closed: on error the previous
 * index stays live and errbuf explains why. */
switch_status_t mm_analysis_reload(mm_analysis_t *an, const char *dsn,
                                   char *errbuf, size_t errlen);

/* Rebuild only the named dn-sets, adopting the rest from the live snapshot.
 *
 * `revision` is the highest na_change_log revision covered by `names` -- the
 * watermark this rebuild is allowed to claim. Pass mm_na_scope_high(); passing
 * na_config.revision instead would silently drop any change committed between
 * the delta query and this call.
 *
 * Returns SWITCH_STATUS_FALSE on anything the narrow path cannot express --
 * a renamed dn-set, a deleted plan, a DB error -- and the caller's correct
 * response is mm_analysis_reload(). The previous index stays live either way. */
switch_status_t mm_analysis_reload_dnsets(mm_analysis_t *an, const char *dsn,
                                          const char *const *names, uint32_t count,
                                          int64_t revision, char *errbuf, size_t errlen);
int64_t mm_analysis_revision(mm_analysis_t *an);

/* Diagnostic: run the normal location and dn-set resolution, then report every
 * candidate the winning dn-set produced for this number. Backs
 * `mmtel analyze <number> candidates`. */
switch_status_t mm_analysis_explain(mm_analysis_t *an, const char *input, int is_called,
                                    const char *call_source, const char *pani,
                                    mm_na_cand_t *out, uint32_t max, uint32_t *count);

#endif
