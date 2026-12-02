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

#include "mm_analysis.h"
#include "mm_na_db.h"
#include <ctype.h>


struct mm_analysis {
	switch_memory_pool_t *pool;   /* config-generation pool: holds this struct only */
	switch_mutex_t       *mutex;  /* serialises cur + every refcount change */
	mm_na_index_t        *cur;
	char                  dsn[256];
};

/* Same shape as mm_config_acquire/mm_config_release: take the reference under
 * the lock, do the work outside it, and free outside it too. */
static mm_na_index_t *na_acquire(mm_analysis_t *an)
{
	mm_na_index_t *ix;
	switch_mutex_lock(an->mutex);
	ix = an->cur;
	if (ix) mm_na_index_ref(ix);
	switch_mutex_unlock(an->mutex);
	return ix;
}

static void na_release(mm_analysis_t *an, mm_na_index_t *ix)
{
	int dead = 0;
	if (!ix) return;
	switch_mutex_lock(an->mutex);
	dead = (mm_na_index_unref(ix) == 0);
	switch_mutex_unlock(an->mutex);
	if (dead) mm_na_index_destroy(ix);
}

/* Publish a freshly built snapshot and retire the old one. The old snapshot
 * stays alive until its last in-flight reader releases it. */
static void na_publish(mm_analysis_t *an, mm_na_index_t *ix)
{
	mm_na_index_t *old;
	int dead;
	switch_mutex_lock(an->mutex);
	old = an->cur;
	an->cur = ix;
	dead = old ? (mm_na_index_unref(old) == 0) : 0;
	switch_mutex_unlock(an->mutex);
	if (dead) mm_na_index_destroy(old);
}

/* --- unchanged from the XML implementation --- */

static void clean_digits(char *dst, size_t dstlen, const char *src)
{
	size_t di = 0;
	const char *q;
	for (q = src; *q && di < dstlen - 1; q++) {
		if (*q == '+' && di == 0) dst[di++] = '+';
		else if (isdigit((unsigned char)*q)) dst[di++] = (char)*q;
	}
	dst[di] = '\0';
}

static void preparse(const char *input, mm_analysis_result_t *res)
{
	char buf[512];
	char *p, *user, *tok;

	switch_snprintf(buf, sizeof(buf), "%s", input ? input : "");
	if ((p = strchr(buf, '@'))) *p = '\0';
	user = buf;
	while (*user == '<' || *user == ' ') user++;
	if (!strncasecmp(user, "sips:", 5)) user += 5;
	else if (!strncasecmp(user, "sip:", 4)) user += 4;
	else if (!strncasecmp(user, "tel:", 4)) user += 4;
	tok = strchr(user, ';');
	if (tok) *tok++ = '\0';
	clean_digits(res->digits, sizeof(res->digits), user);
	while (tok) {
		char *next = strchr(tok, ';');
		if (next) *next++ = '\0';
		if (!strncasecmp(tok, "rn=", 3)) clean_digits(res->lrn, sizeof(res->lrn), tok + 3);
		else if (!strncasecmp(tok, "npdi", 4)) res->npdi = 1;
		tok = next;
	}
}

/* Split a P-Access-Network-Info header into its access-type and one named
 * parameter's value. Returns 1 when the parameter was found. */
static int pani_split(const char *pani, const char *want_param,
                      char *atype, size_t atypelen, char *val, size_t vallen)
{
	char pbuf[512];
	char *semi, *a, *e, *tok;

	atype[0] = val[0] = '\0';
	if (zstr(pani)) return 0;

	switch_snprintf(pbuf, sizeof(pbuf), "%s", pani);
	a = pbuf;
	semi = strchr(pbuf, ';');
	if (semi) *semi++ = '\0';
	while (*a == ' ') a++;
	e = a + strlen(a);
	while (e > a && e[-1] == ' ') *--e = '\0';
	switch_copy_string(atype, a, atypelen);

	for (tok = semi; tok; ) {
		char *next = strchr(tok, ';');
		char *eq;
		if (next) *next++ = '\0';
		while (*tok == ' ') tok++;
		eq = strchr(tok, '=');
		if (eq) {
			*eq++ = '\0';
			if (!strcasecmp(tok, want_param)) {
				size_t vi = 0;
				const char *q;
				for (q = eq; *q && vi < vallen - 1; q++) {
					if (*q != '"') val[vi++] = *q;
				}
				val[vi] = '\0';
				return 1;
			}
		}
		tok = next;
	}
	return 0;
}

/* Expand $1..$9 in tpl from the capture groups of a completed pcre_exec over
 * subject. Used by all three substitution sites -- the PANI token template,
 * a plan rule's replace_tpl, and a DN entry's rewrite_tpl -- so the escape
 * handling can only be got right or wrong in one place. */
static void expand_captures(const char *tpl, const char *subject,
                            const int *ovec, int rc, char *out, size_t outlen)
{
	size_t oi = 0;
	const char *t = tpl;

	/* outlen is size_t, so outlen - 1 below would wrap to SIZE_MAX and write
	 * into a zero-length buffer. Unreachable from today's callers (all pass a
	 * sizeof), but this is a shared helper. */
	if (!outlen) return;

	while (*t && oi < outlen - 1) {
		if (*t == '$' && t[1] >= '1' && t[1] <= '9') {
			int g = t[1] - '0';
			if (g < rc) {
				int s = ovec[2 * g], e = ovec[2 * g + 1];
				int len = e - s;
				if (s >= 0 && len > 0 && oi + (size_t)len < outlen) {
					memcpy(out + oi, subject + s, (size_t)len);
					oi += (size_t)len;
				}
			}
			t += 2;
		} else {
			out[oi++] = *t++;
		}
	}
	out[oi] = '\0';
}

/* --- stage 1: location resolution --- */

static void resolve_location(mm_na_index_t *ix, const char *cs, const char *pani,
                             char *out, size_t outlen)
{
	char token[MM_TOK] = "";
	const mm_na_pani_t *panis;
	const mm_na_locrule_t *locs;
	uint32_t n, i;
	int ovec[30];
	int have_token = 0;    /* a PANI rule actually fired, as opposed to token=="" meaning no PANI */

	out[0] = '\0';

	panis = mm_na_index_panis(ix, &n);
	if (zstr(pani)) n = 0;                       /* no header: skip the table entirely */
	for (i = 0; i < n; i++) {                    /* pre-sorted by priority */
		char atype[MM_TOK], val[128];
		int rc;
		if (!pani_split(pani, panis[i].param, atype, sizeof(atype), val, sizeof(val)))
			continue;
		/* access_type_re: no captures consumed; rc==0 means ovector too small but still
		 * matched; treat any non-negative return as a match. Rule: use >= 0. */
		if (panis[i].has_access_re &&
		    mm_na_re_exec(&panis[i].access_type_re, atype, ovec, 30) < 0) continue;
		rc = mm_na_re_exec(&panis[i].match_re, val, ovec, 30);
		/* match_re: captures ARE consumed for the token template. rc > 0 means ovec
		 * is valid; rc == 0 means matched but ovector too small (captures unavailable).
		 * Both are a hit; skip expansion only when rc == 0. Rule: >= 0 for the hit test,
		 * > 0 to guard expand_captures. */
		if (rc < 0) continue;
		if (rc > 0)
			expand_captures(panis[i].token_tpl, val, ovec, rc, token, sizeof(token));
		/* rc == 0: matched but no usable captures; token stays empty, still break */
		have_token = 1;
		break;                                /* highest-priority match wins */
	}

	locs = mm_na_index_locrules(ix, &n);
	for (i = 0; i < n; i++) {
		/* call_source_re and token_re: no captures consumed; rc==0 is still a match.
		 * Rule: use < 0 (i.e. continue only on definite no-match or error). */
		if (locs[i].has_cs_re &&
		    mm_na_re_exec(&locs[i].call_source_re, cs ? cs : "", ovec, 30) < 0) continue;
		/* A token_re="*"/NULL rule (has_token_re==0) is a PANI-present catch-all,
		 * not a call-source-only fallback -- that's the "Spec-mandated fallback"
		 * below. Without a PANI header at all, or an unrecognized access-type
		 * (both leave token=="" with have_token==0), this rule must not fire. */
		if (!locs[i].has_token_re && !have_token) continue;
		if (locs[i].has_token_re &&
		    mm_na_re_exec(&locs[i].token_re, token, ovec, 30) < 0) continue;
		switch_snprintf(out, outlen, "%s", locs[i].location);
		return;
	}

	/* Spec-mandated fallback, preserved: call-source alone is the final value. */
	if (!zstr(cs)) switch_snprintf(out, outlen, "%s", cs);
}

/* --- stage 4: plan rules --- */

/* Returns 1 when a rule matched (and applied its replace/category), 0 otherwise. */
static int apply_plan(mm_na_plan_t *plan, int is_called, const char *subject,
                      mm_analysis_result_t *res)
{
	uint32_t i;
	int ovec[30];

	for (i = 0; i < plan->rule_count; i++) {
		mm_na_plan_rule_t *r = &plan->rules[i];
		int rc;

		if (r->direction == 1 && is_called) continue;
		if (r->direction == 2 && !is_called) continue;

		if (r->match_mode == 1) {                 /* literal equality, no PCRE */
			if (strcmp(subject, r->match_expr)) continue;
		} else if (r->match_mode == 2) {
			/* Plain regex match; no captures consumed. rc==0 means ovector too small
			 * but pattern still matched. Rule: treat any rc >= 0 as a match. */
			rc = mm_na_re_exec(&r->re, subject, ovec, 30);
			if (rc < 0) continue;
		} else {
			/* match_mode == 3: regex-substitute; captures ARE consumed for replace_tpl.
			 * rc > 0: ovec valid, expand; rc == 0: matched but ovec too small, skip
			 * rewrite but rule is still a hit and category still applies.
			 * Rule: rc < 0 = no match; rc == 0 = match without captures; rc > 0 = match
			 * with captures. */
			rc = mm_na_re_exec(&r->re, subject, ovec, 30);
			if (rc < 0) continue;
			if (rc > 0 && r->replace_tpl) {
				char outb[MM_NUM];
				expand_captures(r->replace_tpl, subject, ovec, rc, outb, sizeof(outb));
				switch_set_string(res->number, outb);
			}
			/* rc == 0: matched; rewrite skipped (captures unavailable) */
		}

		if (r->category) switch_set_string(res->category, r->category);
		res->rule_index = (int)i;
		switch_copy_string(res->plan, plan->name, MM_TOK);
		return 1;
	}
	return 0;
}

/* --- build / run --- */

/* Load rows into a scratch pool, build the index (which owns its own pool),
 * then throw the rows away. Rows are only an intermediate representation, and
 * before this they were allocated from the caller's long-lived pool -- which
 * leaked a full row set on every rebuild. */
static switch_status_t na_load_build(const char *dsn, mm_na_index_t **out,
                                     char *errbuf, size_t errlen)
{
	switch_memory_pool_t *rows_pool = NULL;
	mm_na_rows_t *rows = NULL;
	switch_status_t st;

	switch_core_new_memory_pool(&rows_pool);
	st = mm_na_db_load(dsn, rows_pool, NULL, 0, &rows, errbuf, errlen);
	if (st == SWITCH_STATUS_SUCCESS)
		st = mm_na_index_build(rows, out, errbuf, errlen);
	switch_core_destroy_memory_pool(&rows_pool);
	return st;
}

switch_status_t mm_analysis_build(const char *dsn, switch_memory_pool_t *pool,
                                  mm_analysis_t **out, char *errbuf, size_t errlen)
{
	mm_analysis_t *an;
	mm_na_index_t *ix = NULL;

	if (na_load_build(dsn, &ix, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;

	an = switch_core_alloc(pool, sizeof(*an));
	memset(an, 0, sizeof(*an));
	an->pool = pool;
	switch_mutex_init(&an->mutex, SWITCH_MUTEX_NESTED, pool);
	switch_copy_string(an->dsn, dsn ? dsn : "", sizeof(an->dsn));
	an->cur = ix;
	*out = an;
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_analysis_reload(mm_analysis_t *an, const char *dsn,
                                   char *errbuf, size_t errlen)
{
	mm_na_index_t *ix = NULL;
	if (!an) {
		switch_snprintf(errbuf, errlen, "no analysis handle");
		return SWITCH_STATUS_FALSE;
	}
	/* Fail-closed: build fully into ix before touching an->cur. */
	if (na_load_build(zstr(dsn) ? an->dsn : dsn, &ix, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	na_publish(an, ix);
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_analysis_reload_dnsets(mm_analysis_t *an, const char *dsn,
                                          const char *const *names, uint32_t count,
                                          int64_t revision, char *errbuf, size_t errlen)
{
	switch_memory_pool_t *rows_pool = NULL;
	mm_na_rows_t *rows = NULL;
	mm_na_index_t *old = NULL, *ix = NULL;
	switch_status_t st;

	if (!an || !count) {
		switch_snprintf(errbuf, errlen, "no analysis handle or empty dirty list");
		return SWITCH_STATUS_FALSE;
	}
	if (!(old = na_acquire(an))) {
		switch_snprintf(errbuf, errlen, "no live index to rebuild from");
		return SWITCH_STATUS_FALSE;
	}

	switch_core_new_memory_pool(&rows_pool);
	st = mm_na_db_load(zstr(dsn) ? an->dsn : dsn, rows_pool, names, count,
	                   &rows, errbuf, errlen);
	if (st == SWITCH_STATUS_SUCCESS)
		st = mm_na_index_build_cow(rows, old, names, count, revision, &ix, errbuf, errlen);
	switch_core_destroy_memory_pool(&rows_pool);

	if (st == SWITCH_STATUS_SUCCESS) na_publish(an, ix);
	na_release(an, old);
	return st;
}

int64_t mm_analysis_revision(mm_analysis_t *an)
{
	mm_na_index_t *ix;
	int64_t rev;
	if (!an) return 0;
	ix = na_acquire(an);
	rev = mm_na_index_revision(ix);
	na_release(an, ix);
	return rev;
}

switch_status_t mm_analysis_run(mm_analysis_t *an, const char *input, int is_called,
                                const char *call_source, const char *pani,
                                mm_analysis_result_t *res)
{
	const char *subject;
	mm_na_index_t *ix;
	mm_na_dnset_idx_t *set;
	mm_na_entry_t *best;
	mm_na_plan_t *plan;
	int depth = 0;

	memset(res, 0, sizeof(*res));
	res->rule_index = -1;
	switch_set_string(res->category, "unknown");

	if (!an) return SWITCH_STATUS_FALSE;
	if (!(ix = na_acquire(an))) return SWITCH_STATUS_FALSE;

	preparse(input, res);
	subject = res->lrn[0] ? res->lrn : res->digits;
	switch_set_string(res->number, subject);

	resolve_location(ix, call_source, pani, res->location, sizeof(res->location));

	set = mm_na_index_location(ix, res->location);
	if (!set) set = mm_na_index_default_set(ix);
	if (set) switch_copy_string(res->dn_set, set->name, MM_TOK);

	best = set ? mm_na_dnset_lookup(set, subject) : NULL;
	res->member = best ? 1 : 0;

	if (best) {
		res->entry_id         = best->key.id;
		res->entry_priority   = best->key.priority;
		res->entry_match_type = best->key.match_type;
		if (best->tags) switch_copy_string(res->tags, best->tags, sizeof(res->tags));
		if (best->category) switch_set_string(res->category, best->category);
		/* Copy, do not alias: this result outlives the snapshot's guaranteed
		 * lifetime the moment na_release() runs below. */
		res->attr_count = best->attr_count < MM_NA_ATTR_MAX
		                ? best->attr_count : MM_NA_ATTR_MAX;
		if (best->attr_count > MM_NA_ATTR_MAX) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			                  "mmtel: dn entry %lld has %u attributes, injecting the first %d\n",
			                  (long long)best->key.id, best->attr_count, MM_NA_ATTR_MAX);
		}
		{
			uint32_t a;
			for (a = 0; a < res->attr_count; a++) {
				switch_copy_string(res->attrs[a].akey,
				                   best->attrs[a].akey,   sizeof(res->attrs[a].akey));
				switch_copy_string(res->attrs[a].avalue,
				                   best->attrs[a].avalue, sizeof(res->attrs[a].avalue));
			}
		}

		if (best->rewrite_mode == 1 && best->rewrite_tpl) {
			switch_set_string(res->number, best->rewrite_tpl);
		} else if (best->rewrite_mode == 2 && best->rewrite_tpl && best->has_re) {
			int ovec[30];
			/* rewrite_tpl regex-substitute: captures ARE consumed. rc > 0: ovec valid,
			 * expand; rc == 0: matched but ovec too small, skip rewrite. Rule: use > 0
			 * to guard expand_captures; rc == 0 is a match but we cannot expand. */
			int rc = mm_na_re_exec(&best->re, subject, ovec, 30);
			if (rc > 0) {
				char outb[MM_NUM];
				expand_captures(best->rewrite_tpl, subject, ovec, rc,
				                outb, sizeof(outb));
				switch_set_string(res->number, outb);
			}
			/* rc == 0: matched but captures unavailable; number stays unchanged */
		}
	}

	/* Plan chain. A DN-set member whose local plan matches no rule now falls
	 * through to the plan's fallback instead of being left unclassified.
	 * Metadata (category, tags, attrs) from the matched DN entry is preserved
	 * even when falling through to the global plan. */
	plan = NULL;
	if (best && best->set) plan = mm_na_index_plan_by_id(ix, best->set->plan_id);
	if (!plan) plan = mm_na_index_global_plan(ix);

	while (plan && depth < MM_MAX_PLAN_DEPTH) {
		switch_copy_string(res->plan, plan->name, MM_TOK);
		if (apply_plan(plan, is_called, res->number, res)) break;
		plan = plan->fallback;
		depth++;
	}

	na_release(an, ix);
	return SWITCH_STATUS_SUCCESS;
}

void mm_analysis_status(mm_analysis_t *an, switch_stream_handle_t *stream)
{
	mm_na_index_t *ix = an ? na_acquire(an) : NULL;
	mm_na_index_status(ix, stream);
	if (ix) na_release(an, ix);
}

void mm_analysis_destroy(mm_analysis_t *an)
{
	mm_na_index_t *ix;
	int dead;
	if (!an) return;
	switch_mutex_lock(an->mutex);
	ix = an->cur;
	an->cur = NULL;
	dead = ix ? (mm_na_index_unref(ix) == 0) : 0;
	switch_mutex_unlock(an->mutex);
	if (dead) mm_na_index_destroy(ix);
}

switch_status_t mm_analysis_explain(mm_analysis_t *an, const char *input, int is_called,
                                    const char *call_source, const char *pani,
                                    mm_na_cand_t *out, uint32_t max, uint32_t *count)
{
	mm_analysis_result_t res;
	mm_na_index_t *ix;
	mm_na_dnset_idx_t *set;
	const char *subject;

	*count = 0;
	if (!an) return SWITCH_STATUS_FALSE;
	/* Reuse the real path so the reported dn-set and subject are the ones the
	 * lookup actually used, LRN substitution included. */
	if (mm_analysis_run(an, input, is_called, call_source, pani, &res)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;

	if (!(ix = na_acquire(an))) return SWITCH_STATUS_FALSE;
	set = mm_na_index_dnset(ix, res.dn_set);
	if (!set) set = mm_na_index_default_set(ix);
	subject = res.lrn[0] ? res.lrn : res.digits;
	*count = set ? mm_na_dnset_explain(set, subject, out, max) : 0;
	na_release(an, ix);
	return SWITCH_STATUS_SUCCESS;
}
