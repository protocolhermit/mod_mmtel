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

#include "mm_na_index.h"

struct mm_na_index {
	switch_memory_pool_t *pool;
	int64_t               revision;
	int                    refs;

	mm_na_pani_t         *panis;      uint32_t pani_count;
	mm_na_locrule_t      *locrules;   uint32_t locrule_count;
	switch_hash_t        *locmap;     /* location -> mm_na_dnset_idx_t* */
	switch_hash_t        *dnsets;     /* name     -> mm_na_dnset_idx_t* */
	mm_na_dnset_idx_t   **sets;       uint32_t set_count;
	mm_na_dnset_idx_t    *default_set;
	mm_na_plan_t         *plans;      uint32_t plan_count;
	mm_na_plan_t         *global_plan;
};

/* Dn-set reference counts are touched by the sync thread (adopting into a new
 * snapshot) and by whichever session thread happens to release the last
 * reference to a retiring snapshot. One module-wide lock is enough: every
 * critical section is an integer increment. */
static switch_mutex_t *na_set_lock = NULL;

void mm_na_index_global_init(switch_memory_pool_t *pool)
{
	if (!na_set_lock) switch_mutex_init(&na_set_lock, SWITCH_MUTEX_NESTED, pool);
}

/* Forward declaration: dnset_free() frees regex/hash/trie/range and the pool,
 * mirroring what mm_na_index_destroy() used to do inline per set. */
static void na_re_free(mm_na_re_t *re);

static void dnset_free(mm_na_dnset_idx_t *s)
{
	switch_memory_pool_t *pool = s->pool;
	uint32_t j;
	for (j = 0; j < s->entry_count; j++)
		if (s->entries[j].has_re) na_re_free(&s->entries[j].re);
	if (s->exact) switch_core_hash_destroy(&s->exact);
	mm_na_trie_free(s->trie);
	mm_na_ranges_free(s->ranges);
	switch_core_destroy_memory_pool(&pool);
}

static void dnset_ref(mm_na_dnset_idx_t *s)
{
	switch_mutex_lock(na_set_lock);
	s->refs++;
	switch_mutex_unlock(na_set_lock);
}

static void dnset_release(mm_na_dnset_idx_t *s)
{
	int dead;
	if (!s) return;
	switch_mutex_lock(na_set_lock);
	dead = (--s->refs == 0);
	switch_mutex_unlock(na_set_lock);
	if (dead) dnset_free(s);      /* pool teardown outside the lock */
}

/* Allocate an empty dn-set with its own pool and one reference. */
static mm_na_dnset_idx_t *dnset_new(void)
{
	switch_memory_pool_t *pool = NULL;
	mm_na_dnset_idx_t *s;
	switch_core_new_memory_pool(&pool);
	s = switch_core_alloc(pool, sizeof(*s));
	memset(s, 0, sizeof(*s));
	s->pool = pool;
	s->refs = 1;
	return s;
}

/* --- compiled regex helpers --- */

static int na_re_compile(mm_na_re_t *out, const char *pattern,
                         char *errbuf, size_t errlen)
{
	const char *err = NULL;
	int erroff = 0;

	out->re = pcre_compile(pattern, 0, &err, &erroff, NULL);
	if (!out->re) {
		switch_snprintf(errbuf, errlen, "bad regex '%s' at offset %d: %s",
		                pattern, erroff, err ? err : "?");
		return -1;
	}

	out->extra = pcre_study(out->re, 0, &err);
	if (!out->extra) {
		/* pcre_study legitimately returns NULL with no error when it has
		 * nothing to add; we still need a pcre_extra to carry the limits. */
		out->extra = calloc(1, sizeof(*out->extra));
		if (!out->extra) {
			pcre_free(out->re);
			out->re = NULL;
			switch_snprintf(errbuf, errlen, "out of memory studying '%s'", pattern);
			return -1;
		}
	}
	out->extra->flags |= PCRE_EXTRA_MATCH_LIMIT | PCRE_EXTRA_MATCH_LIMIT_RECURSION;
	out->extra->match_limit           = MM_NA_MATCH_LIMIT;
	out->extra->match_limit_recursion = MM_NA_MATCH_LIMIT_REC;
	return 0;
}

static void na_re_free(mm_na_re_t *re)
{
	if (re->extra) { pcre_free_study(re->extra); re->extra = NULL; }
	if (re->re)    { pcre_free(re->re);          re->re = NULL; }
}

int mm_na_re_exec(const mm_na_re_t *re, const char *subject, int *ovec, int ovecsize)
{
	if (!re || !re->re || !subject) return -1;
	return pcre_exec(re->re, re->extra, subject, (int)strlen(subject),
	                 0, 0, ovec, ovecsize);
}

/* --- plans --- */

static switch_status_t build_plans(mm_na_index_t *ix, mm_na_rows_t *rows,
                                   char *errbuf, size_t errlen)
{
	uint32_t i, j;
	int *fallback_idx;
	int bad = -1;

	ix->plan_count = rows->plan_count;
	if (!ix->plan_count) {
		switch_snprintf(errbuf, errlen, "no enabled plans");
		return SWITCH_STATUS_FALSE;
	}
	ix->plans = switch_core_alloc(ix->pool, sizeof(*ix->plans) * ix->plan_count);
	memset(ix->plans, 0, sizeof(*ix->plans) * ix->plan_count);

	fallback_idx = switch_core_alloc(ix->pool, sizeof(int) * ix->plan_count);

	for (i = 0; i < ix->plan_count; i++) {
		ix->plans[i].id = rows->plans[i].id;
		switch_copy_string(ix->plans[i].name, rows->plans[i].name, MM_NA_NAME);
		fallback_idx[i] = -1;
		if (rows->plans[i].has_fallback) {
			for (j = 0; j < rows->plan_count; j++) {
				if (rows->plans[j].id == rows->plans[i].fallback_plan_id) {
					fallback_idx[i] = (int)j;
					break;
				}
			}
			if (fallback_idx[i] < 0) {
				switch_snprintf(errbuf, errlen,
				                "plan '%s' falls back to unknown plan id %lld",
				                ix->plans[i].name,
				                (long long)rows->plans[i].fallback_plan_id);
				return SWITCH_STATUS_FALSE;
			}
		}
	}

	/* Reject a cycle before it can hang a session thread. */
	if (mm_na_plan_check_cycles(fallback_idx, (int)ix->plan_count, &bad) != 0) {
		switch_snprintf(errbuf, errlen,
		                "plan '%s' has a cyclic or dangling fallback chain",
		                bad >= 0 ? ix->plans[bad].name : "?");
		return SWITCH_STATUS_FALSE;
	}

	/* Cycles are excluded above, so every chain terminates -- but a chain can
	 * still be longer than mm_analysis_run will walk, and a truncated chain
	 * leaves numbers unclassified with no error anywhere. Every other
	 * constraint on this data fails the build loudly; this one should too. */
	for (i = 0; i < ix->plan_count; i++) {
		uint32_t len = 1;
		int cur = (int)i;
		while (fallback_idx[cur] >= 0) {
			cur = fallback_idx[cur];
			if (++len > MM_MAX_PLAN_DEPTH) {
				switch_snprintf(errbuf, errlen,
				                "plan '%s' starts a fallback chain longer than %d plans; "
				                "mm_analysis_run would stop before reaching the end",
				                ix->plans[i].name, MM_MAX_PLAN_DEPTH);
				return SWITCH_STATUS_FALSE;
			}
		}
	}

	for (i = 0; i < ix->plan_count; i++) {
		if (fallback_idx[i] >= 0) ix->plans[i].fallback = &ix->plans[fallback_idx[i]];
	}

	/* Rules arrive ordered by plan_id, priority DESC, seq — count then fill. */
	for (i = 0; i < ix->plan_count; i++) {
		uint32_t n = 0, k = 0;
		for (j = 0; j < rows->planrule_count; j++) {
			if (rows->planrules[j].plan_id == rows->plans[i].id) n++;
		}
		if (!n) continue;
		ix->plans[i].rules = switch_core_alloc(ix->pool, sizeof(mm_na_plan_rule_t) * n);
		memset(ix->plans[i].rules, 0, sizeof(mm_na_plan_rule_t) * n);
		ix->plans[i].rule_count = n;

		for (j = 0; j < rows->planrule_count; j++) {
			mm_na_row_planrule_t *src = &rows->planrules[j];
			mm_na_plan_rule_t *dst;
			if (src->plan_id != rows->plans[i].id) continue;
			dst = &ix->plans[i].rules[k++];
			dst->direction   = src->direction;
			dst->match_mode  = src->match_mode;
			if (!src->match_expr[0]) {
				switch_snprintf(errbuf, errlen,
				                "plan '%s': rule %lld has an empty match_expr",
				                ix->plans[i].name, (long long)src->id);
				return SWITCH_STATUS_FALSE;
			}
			dst->match_expr  = switch_core_strdup(ix->pool, src->match_expr);
			dst->replace_tpl = src->replace_tpl[0]
			                 ? switch_core_strdup(ix->pool, src->replace_tpl) : NULL;
			dst->category    = src->category[0]
			                 ? switch_core_strdup(ix->pool, src->category) : NULL;

			if (src->match_mode == 3 && !dst->replace_tpl) {
				switch_snprintf(errbuf, errlen,
				                "plan '%s': substitute rule '%s' has no replace_tpl",
				                ix->plans[i].name, src->match_expr);
				return SWITCH_STATUS_FALSE;
			}
			/* Mode 1 is literal equality — never touches PCRE, which is both
			 * faster and immune to backtracking blowup. */
			if (src->match_mode != 1) {
				if (na_re_compile(&dst->re, src->match_expr, errbuf, errlen) != 0)
					return SWITCH_STATUS_FALSE;
				dst->has_re = 1;
			}
		}
	}

	for (i = 0; i < ix->plan_count; i++) {
		if (rows->plans[i].id == rows->global_plan_id) ix->global_plan = &ix->plans[i];
	}
	if (!ix->global_plan) {
		switch_snprintf(errbuf, errlen,
		                "na_config.global_plan_id %lld matches no enabled plan",
		                (long long)rows->global_plan_id);
		return SWITCH_STATUS_FALSE;
	}
	return SWITCH_STATUS_SUCCESS;
}

/* --- dn-sets --- */

/* Strips a leading '+' before converting, so "+441000" and "441000" both fall
 * inside a range configured as 441000-441999. The trie deliberately does NOT
 * do this ('+' is a significant symbol there), so ranges and prefixes disagree
 * about whether '+' matters. That asymmetry is inherited verbatim from the
 * legacy implementation (mm_analysis.c num_val vs dnset_member) and is kept for
 * behavioural parity. Revisit in Part 2, not here. */
static uint64_t na_num_val(const char *num)
{
	return strtoull(num && num[0] == '+' ? num + 1 : (num ? num : ""), NULL, 10);
}

/* NULL cow means "build every dn-set from rows". Otherwise a dn-set named in
 * dirty[] is rebuilt from rows and every other one is adopted from cow->old. */
typedef struct {
	mm_na_index_t     *old;
	const char *const *dirty;
	uint32_t           dirty_count;
} na_cow_t;

static int cow_is_dirty(const na_cow_t *cow, const char *name)
{
	uint32_t i;
	if (!cow) return 1;
	for (i = 0; i < cow->dirty_count; i++)
		if (!strcmp(cow->dirty[i], name)) return 1;
	return 0;
}

static switch_status_t build_dnsets(mm_na_index_t *ix, mm_na_rows_t *rows,
                                    const na_cow_t *cow, char *errbuf, size_t errlen)
{
	uint32_t i, j;

	ix->set_count = rows->dnset_count;
	if (!ix->set_count) return SWITCH_STATUS_SUCCESS;

	ix->sets = switch_core_alloc(ix->pool, sizeof(*ix->sets) * ix->set_count);
	memset(ix->sets, 0, sizeof(*ix->sets) * ix->set_count);

	switch_core_hash_init(&ix->dnsets);

	for (i = 0; i < ix->set_count; i++) {
		mm_na_row_dnset_t *srow = &rows->dnsets[i];
		mm_na_dnset_idx_t *set;
		mm_na_range_t *rbuf = NULL;
		uint32_t nent = 0, nrange = 0, nregex = 0, e = 0, k = 0, g = 0;

		if (!cow_is_dirty(cow, srow->name)) {
			/* Adopt: the expensive structures are already built and immutable. */
			mm_na_dnset_idx_t *prev =
				cow->old ? mm_na_index_dnset(cow->old, srow->name) : NULL;
			if (!prev) {
				switch_snprintf(errbuf, errlen,
				                "dn-set '%s' is not dirty but the previous snapshot "
				                "does not have it -- rebuild everything",
				                srow->name);
				return SWITCH_STATUS_FALSE;
			}
			if (!mm_na_index_plan_by_id(ix, prev->plan_id)) {
				switch_snprintf(errbuf, errlen,
				                "adopted dn-set '%s' references plan id %lld, which no "
				                "longer exists -- rebuild everything",
				                srow->name, (long long)prev->plan_id);
				return SWITCH_STATUS_FALSE;
			}
			dnset_ref(prev);
			ix->sets[i] = prev;
			switch_core_hash_insert(ix->dnsets, prev->name, prev);
			continue;
		}

		set = dnset_new();
		ix->sets[i] = set;
		set->id        = srow->id;
		set->plan_id   = srow->plan_id;
		set->built_rev = ix->revision;   /* the snapshot's watermark, not rows->revision */
		switch_copy_string(set->name, srow->name, MM_NA_NAME);

		if (!mm_na_index_plan_by_id(ix, set->plan_id)) {
			switch_snprintf(errbuf, errlen, "dn-set '%s' references unknown plan id %lld",
			                set->name, (long long)srow->plan_id);
			return SWITCH_STATUS_FALSE;
		}

		for (j = 0; j < rows->entry_count; j++) {
			if (rows->entries[j].dn_set_id != srow->id) continue;
			nent++;
			if (rows->entries[j].match_type == MM_NA_RANGE) nrange++;
			if (rows->entries[j].match_type == MM_NA_REGEX) nregex++;
		}

		switch_core_hash_init(&set->exact);
		set->trie = mm_na_trie_new();
		if (!set->trie) {
			switch_snprintf(errbuf, errlen, "dn-set '%s': out of memory", set->name);
			return SWITCH_STATUS_FALSE;
		}
		if (!nent) {
			set->ranges = mm_na_ranges_build(NULL, 0);
			continue;
		}

		set->entries = switch_core_alloc(set->pool, sizeof(mm_na_entry_t) * nent);
		memset(set->entries, 0, sizeof(mm_na_entry_t) * nent);
		set->entry_count = nent;
		set->total = nent;

		if (nrange) {
			rbuf = malloc(sizeof(mm_na_range_t) * nrange);
			if (!rbuf) {
				switch_snprintf(errbuf, errlen,
				                "dn-set '%s': out of memory allocating range buffer",
				                set->name);
				return SWITCH_STATUS_FALSE;
			}
		}
		if (nregex)  set->regex_entries =
		                 switch_core_alloc(set->pool, sizeof(mm_na_entry_t *) * nregex);

		for (j = 0; j < rows->entry_count; j++) {
			mm_na_row_entry_t *src = &rows->entries[j];
			mm_na_entry_t *dst;
			if (src->dn_set_id != srow->id) continue;

			dst = &set->entries[e++];
			dst->set          = set;
			dst->rewrite_mode = src->rewrite_mode;
			dst->rewrite_tpl  = src->rewrite_tpl[0]
			                  ? switch_core_strdup(set->pool, src->rewrite_tpl) : NULL;
			dst->category     = src->category[0]
			                  ? switch_core_strdup(set->pool, src->category) : NULL;
			dst->tags         = src->tags[0]
			                  ? switch_core_strdup(set->pool, src->tags) : NULL;

			dst->key.id         = src->id;
			dst->key.priority   = src->priority;
			dst->key.match_type = src->match_type;

			/* e was post-incremented above; dst is slot e-1, previous is e-2. */
			if (e > 1 && set->entries[e - 2].key.id >= dst->key.id) {
				switch_snprintf(errbuf, errlen,
				                "dn-set '%s': entries are not in ascending id order "
				                "(id %lld follows %lld) -- the loader's ORDER BY id is required "
				                "by na_entry_by_id's binary search",
				                set->name, (long long)dst->key.id,
				                (long long)set->entries[e - 2].key.id);
				goto fail;
			}

			switch (src->match_type) {
			case MM_NA_EXACT:
				if (!src->pattern[0]) {
					switch_snprintf(errbuf, errlen,
					                "dn-set '%s': exact entry %lld has no pattern",
					                set->name, (long long)src->id);
					goto fail;
				}
				dst->key.match_len = (int)strlen(src->pattern);
				{
					mm_na_entry_t *prev = switch_core_hash_find(set->exact, src->pattern);
					/* Duplicate exact patterns are legal (no UNIQUE constraint), so
					 * resolve them the same way the trie and range table do rather
					 * than letting insertion order decide. */
					if (!prev || mm_na_better(&dst->key, &prev->key)) {
						switch_core_hash_insert(set->exact,
						                        switch_core_strdup(set->pool, src->pattern), dst);
					}
				}
				break;

			case MM_NA_PREFIX:
				if (!src->pattern[0]) {
					switch_snprintf(errbuf, errlen,
					                "dn-set '%s': prefix entry %lld has no pattern",
					                set->name, (long long)src->id);
					goto fail;
				}
				dst->key.match_len = (int)strlen(src->pattern);
				if (mm_na_trie_insert(set->trie, src->pattern, &dst->key) != 0) {
					switch_snprintf(errbuf, errlen,
					                "dn-set '%s': prefix '%s' contains an invalid character",
					                set->name, src->pattern);
					goto fail;
				}
				break;

			case MM_NA_RANGE:
				if (!src->range_start[0] || !src->range_end[0]) {
					switch_snprintf(errbuf, errlen,
					                "dn-set '%s': range entry %lld missing a bound",
					                set->name, (long long)src->id);
					goto fail;
				}
				dst->key.match_len =
				    mm_na_range_match_len(src->range_start, src->range_end);
				rbuf[k].start = na_num_val(src->range_start);
				rbuf[k].end   = na_num_val(src->range_end);
				if (rbuf[k].start > rbuf[k].end) {
					switch_snprintf(errbuf, errlen,
					                "dn-set '%s': range entry %lld is inverted (%s > %s)",
					                set->name, (long long)src->id,
					                src->range_start, src->range_end);
					goto fail;
				}
				rbuf[k].key = dst->key;
				k++;
				break;

			case MM_NA_REGEX:
				if (!src->pattern[0]) {
					switch_snprintf(errbuf, errlen,
					                "dn-set '%s': regex entry %lld has no pattern",
					                set->name, (long long)src->id);
					goto fail;
				}
				/* specificity supplies match_len; the default of 0 places an
				 * unconfigured regex below every prefix at equal priority. */
				dst->key.match_len = src->specificity;
				if (na_re_compile(&dst->re, src->pattern, errbuf, errlen) != 0) goto fail;
				dst->has_re = 1;
				set->regex_entries[g++] = dst;
				break;

			default:
				switch_snprintf(errbuf, errlen, "dn-set '%s': entry %lld has unknown "
				                "match_type %d", set->name, (long long)src->id,
				                src->match_type);
				goto fail;
			}

			/* Validate rewrite fields. build_plans already rejects the equivalent
			 * shapes for plan rules; mirror that here so a provisioning error is
			 * caught at index build time rather than silently dropped at runtime. */
			if (dst->rewrite_mode < 0 || dst->rewrite_mode > 2) {
				switch_snprintf(errbuf, errlen,
				                "dn-set '%s': entry %lld has invalid rewrite_mode %d",
				                set->name, (long long)src->id, dst->rewrite_mode);
				goto fail;
			}
			if ((dst->rewrite_mode == 1 || dst->rewrite_mode == 2) && !dst->rewrite_tpl) {
				switch_snprintf(errbuf, errlen,
				                "dn-set '%s': entry %lld rewrite_mode %d requires a rewrite_tpl",
				                set->name, (long long)src->id, dst->rewrite_mode);
				goto fail;
			}
			if (dst->rewrite_mode == 2 && dst->key.match_type != MM_NA_REGEX) {
				switch_snprintf(errbuf, errlen,
				                "dn-set '%s': entry %lld rewrite_mode 2 (regex-substitute) "
				                "requires match_type regex",
				                set->name, (long long)src->id);
				goto fail;
			}

			/* Attach metadata. attrs arrive ordered by entry_id. */
			{
				uint32_t a, n = 0, ai = 0;
				for (a = 0; a < rows->attr_count; a++)
					if (rows->attrs[a].entry_id == src->id) n++;
				if (n) {
					dst->attrs = switch_core_alloc(set->pool, sizeof(mm_na_attr_t) * n);
					dst->attr_count = n;
					for (a = 0; a < rows->attr_count; a++) {
						if (rows->attrs[a].entry_id != src->id) continue;
						dst->attrs[ai].akey =
						    switch_core_strdup(set->pool, rows->attrs[a].akey);
						dst->attrs[ai].avalue =
						    switch_core_strdup(set->pool, rows->attrs[a].avalue);
						ai++;
					}
				}
			}
		}

		set->regex_count = g;
		set->ranges = mm_na_ranges_build(rbuf, k);
		free(rbuf);
		rbuf = NULL;
		if (!set->ranges) {
			switch_snprintf(errbuf, errlen, "dn-set '%s': range flattening failed",
			                set->name);
			return SWITCH_STATUS_FALSE;
		}
		continue;

fail:
		free(rbuf);
		return SWITCH_STATUS_FALSE;
	}

	/* Dirty (rebuilt) sets are not yet in the hash -- the adopt path inserts
	 * adopted ones inline, but the build path defers to here. Insert the
	 * remainder and resolve default_set over the whole array. Re-inserting an
	 * already-present key with the same pointer is a harmless no-op. */
	for (i = 0; i < ix->set_count; i++) {
		switch_core_hash_insert(ix->dnsets, ix->sets[i]->name, ix->sets[i]);
		if (rows->default_dn_set_id && rows->dnsets[i].id == rows->default_dn_set_id) {
			ix->default_set = ix->sets[i];
		}
	}

	switch_core_hash_init(&ix->locmap);
	for (i = 0; i < rows->locmap_count; i++) {
		for (j = 0; j < ix->set_count; j++) {
			if (rows->dnsets[j].id == rows->locmaps[i].dn_set_id) {
				switch_core_hash_insert(ix->locmap,
				    switch_core_strdup(ix->pool, rows->locmaps[i].location), ix->sets[j]);
				break;
			}
		}
		if (j == ix->set_count) {
			switch_snprintf(errbuf, errlen,
			                "location '%s' maps to unknown or disabled dn-set id %lld",
			                rows->locmaps[i].location,
			                (long long)rows->locmaps[i].dn_set_id);
			return SWITCH_STATUS_FALSE;
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

/* --- location resolution rules --- */

static switch_status_t build_location_rules(mm_na_index_t *ix, mm_na_rows_t *rows,
                                            char *errbuf, size_t errlen)
{
	uint32_t i;

	ix->pani_count = rows->pani_count;
	if (ix->pani_count) {
		ix->panis = switch_core_alloc(ix->pool, sizeof(*ix->panis) * ix->pani_count);
		memset(ix->panis, 0, sizeof(*ix->panis) * ix->pani_count);
		for (i = 0; i < ix->pani_count; i++) {
			mm_na_row_pani_t *src = &rows->panis[i];
			mm_na_pani_t *dst = &ix->panis[i];
			if (!src->param[0] || !src->match_re[0] || !src->token_tpl[0]) {
				switch_snprintf(errbuf, errlen,
				                "na_pani_rule %lld needs param, match_re and token_tpl",
				                (long long)src->id);
				return SWITCH_STATUS_FALSE;
			}
			dst->param     = switch_core_strdup(ix->pool, src->param);
			dst->token_tpl = switch_core_strdup(ix->pool, src->token_tpl);
			if (na_re_compile(&dst->match_re, src->match_re, errbuf, errlen) != 0)
				return SWITCH_STATUS_FALSE;
			if (src->access_type_re[0]) {
				if (na_re_compile(&dst->access_type_re, src->access_type_re,
				                  errbuf, errlen) != 0) return SWITCH_STATUS_FALSE;
				dst->has_access_re = 1;
			}
		}
	}

	ix->locrule_count = rows->locrule_count;
	if (ix->locrule_count) {
		ix->locrules = switch_core_alloc(ix->pool,
		                                 sizeof(*ix->locrules) * ix->locrule_count);
		memset(ix->locrules, 0, sizeof(*ix->locrules) * ix->locrule_count);
		for (i = 0; i < ix->locrule_count; i++) {
			mm_na_row_locrule_t *src = &rows->locrules[i];
			mm_na_locrule_t *dst = &ix->locrules[i];
			if (!src->location[0]) {
				switch_snprintf(errbuf, errlen,
				                "na_location_rule %lld has no location",
				                (long long)src->id);
				return SWITCH_STATUS_FALSE;
			}
			dst->location = switch_core_strdup(ix->pool, src->location);
			if (src->call_source_re[0]) {
				if (na_re_compile(&dst->call_source_re, src->call_source_re,
				                  errbuf, errlen) != 0) return SWITCH_STATUS_FALSE;
				dst->has_cs_re = 1;
			}
			if (src->token_re[0]) {
				if (na_re_compile(&dst->token_re, src->token_re, errbuf, errlen) != 0)
					return SWITCH_STATUS_FALSE;
				dst->has_token_re = 1;
			}
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

/* --- entry point --- */

mm_na_plan_t *mm_na_index_plan_by_id(const mm_na_index_t *ix, int64_t plan_id)
{
	uint32_t i;
	if (!ix) return NULL;
	for (i = 0; i < ix->plan_count; i++)
		if (ix->plans[i].id == plan_id) return &ix->plans[i];
	return NULL;
}

static switch_status_t index_build_common(mm_na_rows_t *rows, const na_cow_t *cow,
                                          int64_t revision, mm_na_index_t **out,
                                          char *errbuf, size_t errlen)
{
	switch_memory_pool_t *pool = NULL;
	mm_na_index_t *ix;

	switch_core_new_memory_pool(&pool);
	ix = switch_core_alloc(pool, sizeof(*ix));
	memset(ix, 0, sizeof(*ix));
	ix->pool = pool;
	ix->refs = 1;
	ix->revision = revision;

	if (build_plans(ix, rows, errbuf, errlen) != SWITCH_STATUS_SUCCESS)          goto fail;
	if (build_dnsets(ix, rows, cow, errbuf, errlen) != SWITCH_STATUS_SUCCESS)    goto fail;
	if (build_location_rules(ix, rows, errbuf, errlen) != SWITCH_STATUS_SUCCESS) goto fail;

	if (rows->default_dn_set_id && !ix->default_set) {
		switch_snprintf(errbuf, errlen,
		                "na_config.default_dn_set_id %lld matches no enabled dn-set",
		                (long long)rows->default_dn_set_id);
		goto fail;
	}

	*out = ix;
	return SWITCH_STATUS_SUCCESS;

fail:
	mm_na_index_destroy(ix);
	return SWITCH_STATUS_FALSE;
}

switch_status_t mm_na_index_build(mm_na_rows_t *rows, mm_na_index_t **out,
                                  char *errbuf, size_t errlen)
{
	/* A full build read every table in one go, so na_config.revision is exactly
	 * what this snapshot contains. Only the partial path needs a watermark. */
	return index_build_common(rows, NULL, rows->revision, out, errbuf, errlen);
}

switch_status_t mm_na_index_build_cow(mm_na_rows_t *rows, mm_na_index_t *old,
                                      const char *const *dirty, uint32_t dirty_count,
                                      int64_t revision, mm_na_index_t **out,
                                      char *errbuf, size_t errlen)
{
	na_cow_t cow;
	uint32_t i, j;

	if (!old || !dirty_count) {
		switch_snprintf(errbuf, errlen, "cow rebuild needs a previous snapshot and a dirty list");
		return SWITCH_STATUS_FALSE;
	}
	/* Every dirty name must still name a loaded dn-set. If one does not, the
	 * dn-set was renamed or disabled, which is a topology change this path
	 * cannot express. */
	for (i = 0; i < dirty_count; i++) {
		int found = 0;
		for (j = 0; j < rows->dnset_count; j++)
			if (!strcmp(rows->dnsets[j].name, dirty[i])) { found = 1; break; }
		if (!found) {
			switch_snprintf(errbuf, errlen,
			                "dirty dn-set '%s' is not an enabled dn-set any more",
			                dirty[i]);
			return SWITCH_STATUS_FALSE;
		}
	}

	cow.old = old;
	cow.dirty = dirty;
	cow.dirty_count = dirty_count;
	return index_build_common(rows, &cow, revision, out, errbuf, errlen);
}

void mm_na_index_ref(mm_na_index_t *ix)
{
	if (ix) ix->refs++;
}

int mm_na_index_unref(mm_na_index_t *ix)
{
	if (!ix) return 0;
	return --ix->refs;
}

/* --- lookup helpers --- */

/* Entries within a set are stored in ascending id order (the loader selects
 * ORDER BY id), so a binary search recovers the payload for a key. */
static mm_na_entry_t *na_entry_by_id(const mm_na_dnset_idx_t *set, int64_t id)
{
	int lo = 0, hi = (int)set->entry_count - 1;
	while (lo <= hi) {
		int mid = lo + (hi - lo) / 2;
		if (set->entries[mid].key.id < id)      lo = mid + 1;
		else if (set->entries[mid].key.id > id) hi = mid - 1;
		else return &set->entries[mid];
	}
	return NULL;
}

/* --- lookup --- */

mm_na_entry_t *mm_na_dnset_lookup(const mm_na_dnset_idx_t *set, const char *number)
{
	mm_na_entry_t *best = NULL;
	mm_na_key_t   *bkey = NULL;
	mm_na_key_t    tkey, rkey;
	uint32_t i;

	if (!set || !number || !*number) return NULL;

	/* Recover an entry from a key returned by the trie or the range table.
	 * Entries are ordered by id within the set, so this is a binary search.
	 * ponytail: O(log n) with n = the dn-set's entry count; it runs at most
	 * twice per analysis. If it ever shows up in a profile, store the array
	 * slot alongside the id in mm_na_key_t. */
	#define FIND_BY_ID(_k) na_entry_by_id(set, (_k).id)

	if (set->exact) {
		mm_na_entry_t *e = switch_core_hash_find(set->exact, number);
		if (e && mm_na_better(&e->key, bkey)) { best = e; bkey = &e->key; }
	}

	if (set->trie && mm_na_trie_lookup(set->trie, number, &tkey)) {
		if (mm_na_better(&tkey, bkey)) {
			mm_na_entry_t *e = FIND_BY_ID(tkey);
			if (e) { best = e; bkey = &e->key; }
		}
	}

	if (set->ranges && mm_na_ranges_lookup(set->ranges, na_num_val(number), &rkey)) {
		if (mm_na_better(&rkey, bkey)) {
			mm_na_entry_t *e = FIND_BY_ID(rkey);
			if (e) { best = e; bkey = &e->key; }
		}
	}

	for (i = 0; i < set->regex_count; i++) {
		mm_na_entry_t *e = set->regex_entries[i];
		int ovec[30];
		if (!mm_na_better(&e->key, bkey)) continue;   /* cannot win: skip the exec */
		/* pcre_exec returns 0 when the ovector is too small for all captures —
		 * the pattern still matched. mm_na_re_exec returns -1 for its own NULL
		 * guard, so any negative value means no-match or bad input. */
		if (mm_na_re_exec(&e->re, number, ovec, 30) >= 0) { best = e; bkey = &e->key; }
	}

	#undef FIND_BY_ID
	return best;
}

static void cand_add(mm_na_cand_t *out, uint32_t max, uint32_t *n,
                     const char *source, const mm_na_key_t *k)
{
	if (*n >= max) return;
	out[*n].source     = source;
	out[*n].id         = k->id;
	out[*n].priority   = k->priority;
	out[*n].match_len  = k->match_len;
	out[*n].match_type = k->match_type;
	out[*n].winner     = 0;
	(*n)++;
}

uint32_t mm_na_dnset_explain(const mm_na_dnset_idx_t *set, const char *number,
                             mm_na_cand_t *out, uint32_t max)
{
	uint32_t n = 0, i, best = 0;
	mm_na_key_t tkey, rkey;

	if (!set || !number || !*number || !max) return 0;

	if (set->exact) {
		mm_na_entry_t *e = switch_core_hash_find(set->exact, number);
		if (e) cand_add(out, max, &n, "exact", &e->key);
	}
	if (set->trie && mm_na_trie_lookup(set->trie, number, &tkey))
		cand_add(out, max, &n, "prefix", &tkey);
	if (set->ranges && mm_na_ranges_lookup(set->ranges, na_num_val(number), &rkey))
		cand_add(out, max, &n, "range", &rkey);

	for (i = 0; i < set->regex_count; i++) {
		mm_na_entry_t *e = set->regex_entries[i];
		int ovec[30];
		/* No mm_na_better() short-circuit here: a candidate that cannot win is
		 * exactly the one the operator needs to see. */
		if (mm_na_re_exec(&e->re, number, ovec, 30) >= 0)
			cand_add(out, max, &n, "regex", &e->key);
	}

	/* Mark the winner with the same comparator the lookup uses, so the two can
	 * never disagree about who won. */
	for (i = 1; i < n; i++) {
		mm_na_key_t a = { out[i].id,    out[i].priority,    out[i].match_len,    out[i].match_type };
		mm_na_key_t b = { out[best].id, out[best].priority, out[best].match_len, out[best].match_type };
		if (mm_na_better(&a, &b)) best = i;
	}
	if (n) out[best].winner = 1;
	return n;
}

/* --- accessors --- */

mm_na_dnset_idx_t *mm_na_index_dnset(const mm_na_index_t *ix, const char *name)
{
	if (!ix || !ix->dnsets || zstr(name)) return NULL;
	return switch_core_hash_find(ix->dnsets, name);
}

mm_na_dnset_idx_t *mm_na_index_location(const mm_na_index_t *ix, const char *loc)
{
	if (!ix || !ix->locmap || zstr(loc)) return NULL;
	return switch_core_hash_find(ix->locmap, loc);
}

mm_na_dnset_idx_t *mm_na_index_default_set(const mm_na_index_t *ix)
{
	return ix ? ix->default_set : NULL;
}

mm_na_plan_t *mm_na_index_global_plan(const mm_na_index_t *ix)
{
	return ix ? ix->global_plan : NULL;
}

int64_t mm_na_index_revision(const mm_na_index_t *ix)
{
	return ix ? ix->revision : 0;
}

const mm_na_pani_t *mm_na_index_panis(const mm_na_index_t *ix, uint32_t *count)
{
	*count = ix ? ix->pani_count : 0;
	return ix ? ix->panis : NULL;
}

const mm_na_locrule_t *mm_na_index_locrules(const mm_na_index_t *ix, uint32_t *count)
{
	*count = ix ? ix->locrule_count : 0;
	return ix ? ix->locrules : NULL;
}

void mm_na_index_status(const mm_na_index_t *ix, switch_stream_handle_t *stream)
{
	uint32_t i;
	if (!ix) { stream->write_function(stream, "number-analysis: no index loaded\n"); return; }
	stream->write_function(stream, "number-analysis revision: %lld\n",
	                       (long long)ix->revision);
	for (i = 0; i < ix->set_count; i++) {
		mm_na_dnset_idx_t *s = ix->sets[i];
		mm_na_plan_t *p = mm_na_index_plan_by_id(ix, s->plan_id);
		stream->write_function(stream, "dn-set %s: %u entries (plan %s, built@rev %lld)\n",
		                       s->name, s->total, p ? p->name : "?",
		                       (long long)s->built_rev);
	}
	stream->write_function(stream, "default dn-set: %s\n",
	                       ix->default_set ? ix->default_set->name : "(none)");
	stream->write_function(stream, "global plan: %s\n",
	                       ix->global_plan ? ix->global_plan->name : "(none)");
}

/* --- teardown --- */

void mm_na_index_destroy(mm_na_index_t *ix)
{
	uint32_t i, j;

	if (!ix) return;

	for (i = 0; i < ix->plan_count; i++) {
		for (j = 0; j < ix->plans[i].rule_count; j++) {
			if (ix->plans[i].rules[j].has_re) na_re_free(&ix->plans[i].rules[j].re);
		}
	}
	/* Each dn-set owns its own pool and reference count now: drop this
	 * snapshot's reference and free only the ones no other snapshot still
	 * holds. dnset_release() frees the pool outside na_set_lock. */
	for (i = 0; i < ix->set_count; i++) dnset_release(ix->sets[i]);
	for (i = 0; i < ix->pani_count; i++) {
		na_re_free(&ix->panis[i].match_re);
		if (ix->panis[i].has_access_re) na_re_free(&ix->panis[i].access_type_re);
	}
	for (i = 0; i < ix->locrule_count; i++) {
		if (ix->locrules[i].has_cs_re)    na_re_free(&ix->locrules[i].call_source_re);
		if (ix->locrules[i].has_token_re) na_re_free(&ix->locrules[i].token_re);
	}
	if (ix->dnsets) switch_core_hash_destroy(&ix->dnsets);
	if (ix->locmap) switch_core_hash_destroy(&ix->locmap);

	/* Everything else was allocated from this pool, including ix itself, so
	 * read nothing from ix after this line. */
	{
		switch_memory_pool_t *pool = ix->pool;
		switch_core_destroy_memory_pool(&pool);
	}
}
