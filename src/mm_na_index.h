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

#ifndef MM_NA_INDEX_H
#define MM_NA_INDEX_H
#include <switch.h>
#include <pcre.h>
#include "mm_na_match.h"
#include "mm_na_db.h"

/* Operator-supplied regexes run on the session thread, so every one of them
 * is compiled with explicit limits. A pathological pattern fails its match
 * instead of hanging a call. */
#define MM_NA_MATCH_LIMIT       100000
#define MM_NA_MATCH_LIMIT_REC   1000

/* Longest plan fallback chain, counted in plans tried (so 4 plans = 3 hops).
 * mm_analysis_run stops here at runtime; build_plans rejects any chain longer
 * than this, so the cap is a validated contract rather than silent truncation.
 * Both must use this constant or they can drift apart. */
#define MM_MAX_PLAN_DEPTH 4

typedef struct {
	pcre       *re;
	pcre_extra *extra;
} mm_na_re_t;

typedef struct {
	const char *akey;
	const char *avalue;
} mm_na_attr_t;

typedef struct mm_na_dnset_idx mm_na_dnset_idx_t;

typedef struct {
	mm_na_key_t         key;          /* id, priority, match_len, match_type */
	const char         *category;     /* NULL if unset */
	const char         *tags;
	const char         *rewrite_tpl;
	int                 rewrite_mode; /* 0 none, 1 literal, 2 regex-substitute */
	mm_na_re_t          re;           /* compiled only for MM_NA_REGEX */
	int                 has_re;
	mm_na_attr_t       *attrs;
	uint32_t            attr_count;
	mm_na_dnset_idx_t  *set;          /* owning dn-set, for plan resolution */
} mm_na_entry_t;

typedef struct {
	int         direction;   /* 0 both, 1 calling, 2 called */
	int         match_mode;  /* 1 full, 2 regex, 3 regex-substitute */
	const char *match_expr;
	const char *replace_tpl;
	const char *category;
	mm_na_re_t  re;
	int         has_re;
} mm_na_plan_rule_t;

typedef struct mm_na_plan {
	int64_t             id;           /* na_plan.id, for mm_na_index_plan_by_id() */
	char                name[MM_NA_NAME];
	struct mm_na_plan  *fallback;     /* NULL = chain ends here */
	mm_na_plan_rule_t  *rules;
	uint32_t            rule_count;
} mm_na_plan_t;

/* One dn-set's matching structures.
 *
 * This is the copy-on-write unit (§5.3): it owns its own memory pool and is
 * reference counted, so a new snapshot can adopt an unchanged dn-set by
 * pointer instead of rebuilding two million entries to pick up one.
 *
 * Note plan_id rather than a plan pointer. An adopted dn-set outlives the
 * snapshot that built it, and a plan pointer would then aim into a pool that
 * snapshot owned -- a use-after-free the moment two snapshots retire out of
 * order. The id is resolved against the current snapshot instead, by
 * mm_na_index_plan_by_id(). */
struct mm_na_dnset_idx {
	switch_memory_pool_t *pool;      /* this dn-set's own pool */
	int              refs;           /* snapshots referencing it; see na_set_lock */
	int64_t          id;             /* na_dn_set.id */
	char             name[MM_NA_NAME];
	int64_t          plan_id;        /* resolved via mm_na_index_plan_by_id() */
	int64_t          built_rev;      /* na_config.revision this was built from */
	switch_hash_t   *exact;          /* pattern -> mm_na_entry_t* */
	mm_na_trie_t    *trie;
	mm_na_ranges_t  *ranges;
	mm_na_entry_t  **regex_entries;  /* load order; mm_na_better() picks the winner */
	uint32_t         regex_count;
	mm_na_entry_t   *entries;        /* all entries, sorted by id */
	uint32_t         entry_count;
	uint32_t         total;          /* for `mmtel status` */
};

typedef struct mm_na_index mm_na_index_t;

/* Build an immutable index from loaded rows. The index allocates and owns its
 * own memory pool, so retiring a snapshot is one mm_na_index_destroy() call and
 * repeated rebuilds cannot grow the config generation's pool. Fail-closed: on
 * any error the partially built index is destroyed, *out is untouched, and
 * errbuf explains why, so the caller keeps its previous index. */
switch_status_t mm_na_index_build(mm_na_rows_t *rows, mm_na_index_t **out,
                                  char *errbuf, size_t errlen);

/* Initialise the lock guarding dn-set reference counts. Call once from
 * mod_mmtel_load() before any index is built. */
void mm_na_index_global_init(switch_memory_pool_t *pool);

/* Resolve a dn-set's plan within this snapshot. Returns NULL if the plan is
 * gone, which the caller treats as "fall back to the global plan".
 *
 * ponytail: a linear scan. Plans number in the tens -- the sandbox has three --
 * so this is a handful of int64 compares per call, cheaper than a hash lookup
 * and with nothing to keep in sync. Build a hash here if plan counts ever reach
 * the hundreds. */
mm_na_plan_t *mm_na_index_plan_by_id(const mm_na_index_t *ix, int64_t plan_id);

/* Build a snapshot that rebuilds only the named dn-sets and adopts every other
 * dn-set from `old` by reference. `rows` must have been loaded with the same
 * dirty list, so entries for clean dn-sets are absent.
 *
 * `revision` is the watermark to stamp on the result, and it must be the
 * highest na_change_log revision this rebuild actually applied -- NOT
 * na_config.revision. Provisioning can bump na_config between the delta query
 * and the load; stamping the newer value would mark this node current for a
 * change whose dn-set was never rebuilt, and the next poll would see nothing
 * to do. Under-claiming costs one redundant cycle. Over-claiming loses the
 * change permanently.
 *
 * Fail-closed, and fails rather than guesses: a dirty name unknown to `rows`, a
 * clean dn-set missing from `old`, or an adopted dn-set whose plan_id no longer
 * resolves all return SWITCH_STATUS_FALSE with an explanation. The caller's
 * correct response is a full rebuild, not an override. */
switch_status_t mm_na_index_build_cow(mm_na_rows_t *rows, mm_na_index_t *old,
                                      const char *const *dirty, uint32_t dirty_count,
                                      int64_t revision, mm_na_index_t **out,
                                      char *errbuf, size_t errlen);

/* Frees the compiled PCREs, tries, flattened ranges and switch hashes, then
 * destroys the index's pool. Safe to call from any thread; must be called only
 * once the reference count has reached zero. */
void mm_na_index_destroy(mm_na_index_t *ix);

/* Reference counting. Both must be called with the caller's own lock held --
 * mm_analysis.c serialises them on its swap mutex, exactly the way mm_config.c
 * serialises mm_cfg_gen_t.refs on C.mutex. mm_na_index_unref() returns the
 * number of references remaining; at 0 the caller drops its lock and calls
 * mm_na_index_destroy(). Freeing outside the lock matters: a 2M-row pool
 * teardown must never run with the swap mutex held. */
void mm_na_index_ref(mm_na_index_t *ix);
int  mm_na_index_unref(mm_na_index_t *ix);

mm_na_dnset_idx_t *mm_na_index_dnset(const mm_na_index_t *ix, const char *name);
mm_na_dnset_idx_t *mm_na_index_location(const mm_na_index_t *ix, const char *loc);
mm_na_dnset_idx_t *mm_na_index_default_set(const mm_na_index_t *ix);
mm_na_plan_t      *mm_na_index_global_plan(const mm_na_index_t *ix);
int64_t            mm_na_index_revision(const mm_na_index_t *ix);
void               mm_na_index_status(const mm_na_index_t *ix, switch_stream_handle_t *stream);

/* Match number against every structure in set, returning the single best
 * entry by mm_na_better(), or NULL. */
mm_na_entry_t *mm_na_dnset_lookup(const mm_na_dnset_idx_t *set, const char *number);

/* One candidate considered during a lookup, for `mmtel analyze … candidates`. */
typedef struct {
	const char *source;      /* "exact" | "prefix" | "range" | "regex" */
	int64_t     id;
	int         priority;
	int         match_len;
	int         match_type;
	int         winner;      /* 1 on the entry mm_na_dnset_lookup() would return */
} mm_na_cand_t;

/* Diagnostic sibling of mm_na_dnset_lookup(): reports every structure that
 * produced a candidate, so an operator can see WHY a short high-priority prefix
 * beat a specific number instead of inferring it from a misroute.
 *
 * Reports each structure's best candidate plus every regex that matched -- not
 * every row that could conceivably match. Overlapping ranges are already
 * flattened to one winner per span at build time (§7.4), so a losing range is
 * genuinely gone; it could only ever have been masked by another range, and
 * that comparison was already resolved correctly.
 *
 * Off the call path: unlike the lookup, this executes every regex. Returns the
 * number of candidates written, capped at max. */
uint32_t mm_na_dnset_explain(const mm_na_dnset_idx_t *set, const char *number,
                             mm_na_cand_t *out, uint32_t max);

/* Location resolution inputs, exposed so mm_analysis.c can drive them. */
typedef struct {
	mm_na_re_t  access_type_re;
	int         has_access_re;
	const char *param;
	mm_na_re_t  match_re;
	const char *token_tpl;
} mm_na_pani_t;

typedef struct {
	mm_na_re_t  call_source_re;
	int         has_cs_re;
	mm_na_re_t  token_re;
	int         has_token_re;
	const char *location;
} mm_na_locrule_t;

const mm_na_pani_t    *mm_na_index_panis(const mm_na_index_t *ix, uint32_t *count);
const mm_na_locrule_t *mm_na_index_locrules(const mm_na_index_t *ix, uint32_t *count);

/* Execute a compiled regex. Returns the pcre_exec return code: > 0 on match
 * with ovec filled, 0 if ovec was too small, negative on no-match or on
 * hitting the match limit. */
int mm_na_re_exec(const mm_na_re_t *re, const char *subject, int *ovec, int ovecsize);

#endif
