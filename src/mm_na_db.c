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

#include "mm_na_db.h"

/* Two passes per table: COUNT(*) to size the array, then SELECT to fill it.
 * ponytail: a counted pass costs one extra round trip per table at load time
 * and buys exact allocation with no growth logic. Revisit only if load
 * latency ever matters, which it does not -- this runs at startup and reload. */

typedef struct {
	mm_na_rows_t *rows;
	uint32_t      idx;
} load_ctx_t;

static void copy_field(char *dst, size_t dstlen, const char *src)
{
	if (!src) { dst[0] = '\0'; return; }
	switch_copy_string(dst, src, dstlen);
}

static int64_t to_i64(const char *s) { return s ? strtoll(s, NULL, 10) : 0; }
static int     to_int(const char *s) { return s ? atoi(s) : 0; }

static int count_cb(void *pArg, int argc, char **argv, char **cols)
{
	uint32_t *n = (uint32_t *)pArg;
	(void)argc; (void)cols;
	*n = argv[0] ? (uint32_t)strtoul(argv[0], NULL, 10) : 0;
	return 0;
}

static switch_status_t count_rows(switch_cache_db_handle_t *dbh, const char *sql,
                                  uint32_t *out, char *errbuf, size_t errlen)
{
	char *err = NULL;
	*out = 0;
	if (switch_cache_db_execute_sql_callback(dbh, sql, count_cb, out, &err)
	    != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "count failed: %s", err ? err : "?");
		switch_safe_free(err);
		return SWITCH_STATUS_FALSE;
	}
	switch_safe_free(err);
	return SWITCH_STATUS_SUCCESS;
}

/* argv mapping: 0=id, 1=name, 2=plan_id */
static int cb_dnset(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_dnset_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->dnset_count) return 0;
	r = &c->rows->dnsets[c->idx++];
	r->id = to_i64(argv[0]);
	copy_field(r->name, sizeof(r->name), argv[1]);
	r->plan_id = to_i64(argv[2]);
	return 0;
}

/* argv mapping: 0=id, 1=dn_set_id, 2=match_type, 3=pattern, 4=range_start,
 *               5=range_end, 6=priority, 7=specificity, 8=rewrite_mode,
 *               9=rewrite_tpl, 10=category, 11=tags */
static int cb_entry(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_entry_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->entry_count) return 0;
	r = &c->rows->entries[c->idx++];
	r->id           = to_i64(argv[0]);
	r->dn_set_id    = to_i64(argv[1]);
	r->match_type   = to_int(argv[2]);
	copy_field(r->pattern,     sizeof(r->pattern),     argv[3]);
	copy_field(r->range_start, sizeof(r->range_start), argv[4]);
	copy_field(r->range_end,   sizeof(r->range_end),   argv[5]);
	r->priority     = to_int(argv[6]);
	r->specificity  = to_int(argv[7]);
	r->rewrite_mode = to_int(argv[8]);
	copy_field(r->rewrite_tpl, sizeof(r->rewrite_tpl), argv[9]);
	copy_field(r->category,    sizeof(r->category),    argv[10]);
	copy_field(r->tags,        sizeof(r->tags),        argv[11]);
	return 0;
}

/* argv mapping: 0=entry_id, 1=akey, 2=avalue */
static int cb_attr(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_attr_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->attr_count) return 0;
	r = &c->rows->attrs[c->idx++];
	r->entry_id = to_i64(argv[0]);
	copy_field(r->akey,   sizeof(r->akey),   argv[1]);
	copy_field(r->avalue, sizeof(r->avalue), argv[2]);
	return 0;
}

/* argv mapping: 0=id, 1=name, 2=fallback_plan_id (nullable) */
static int cb_plan(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_plan_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->plan_count) return 0;
	r = &c->rows->plans[c->idx++];
	r->id = to_i64(argv[0]);
	copy_field(r->name, sizeof(r->name), argv[1]);
	r->has_fallback = argv[2] ? 1 : 0;
	r->fallback_plan_id = to_i64(argv[2]);
	return 0;
}

/* argv mapping: 0=id, 1=plan_id, 2=direction, 3=match_mode, 4=match_expr,
 *               5=replace_tpl, 6=category, 7=priority, 8=seq */
static int cb_planrule(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_planrule_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->planrule_count) return 0;
	r = &c->rows->planrules[c->idx++];
	r->id         = to_i64(argv[0]);
	r->plan_id    = to_i64(argv[1]);
	r->direction  = to_int(argv[2]);
	r->match_mode = to_int(argv[3]);
	copy_field(r->match_expr,  sizeof(r->match_expr),  argv[4]);
	copy_field(r->replace_tpl, sizeof(r->replace_tpl), argv[5]);
	copy_field(r->category,    sizeof(r->category),    argv[6]);
	r->priority = to_int(argv[7]);
	r->seq      = to_int(argv[8]);
	return 0;
}

/* argv mapping: 0=id, 1=access_type_re, 2=param, 3=match_re,
 *               4=token_tpl, 5=priority */
static int cb_pani(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_pani_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->pani_count) return 0;
	r = &c->rows->panis[c->idx++];
	r->id = to_i64(argv[0]);
	copy_field(r->access_type_re, sizeof(r->access_type_re), argv[1]);
	copy_field(r->param,          sizeof(r->param),          argv[2]);
	copy_field(r->match_re,       sizeof(r->match_re),       argv[3]);
	copy_field(r->token_tpl,      sizeof(r->token_tpl),      argv[4]);
	r->priority = to_int(argv[5]);
	return 0;
}

/* argv mapping: 0=id, 1=call_source_re, 2=token_re, 3=location, 4=priority */
static int cb_locrule(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_locrule_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->locrule_count) return 0;
	r = &c->rows->locrules[c->idx++];
	r->id = to_i64(argv[0]);
	copy_field(r->call_source_re, sizeof(r->call_source_re), argv[1]);
	copy_field(r->token_re,       sizeof(r->token_re),       argv[2]);
	copy_field(r->location,       sizeof(r->location),       argv[3]);
	r->priority = to_int(argv[4]);
	return 0;
}

/* argv mapping: 0=id, 1=location, 2=dn_set_id */
static int cb_locmap(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_na_row_locmap_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->locmap_count) return 0;
	r = &c->rows->locmaps[c->idx++];
	r->id = to_i64(argv[0]);
	copy_field(r->location, sizeof(r->location), argv[1]);
	r->dn_set_id = to_i64(argv[2]);
	return 0;
}

/* argv mapping: 0=revision, 1=default_dn_set_id, 2=global_plan_id */
static int cb_config(void *pArg, int argc, char **argv, char **cols)
{
	mm_na_rows_t *rows = pArg;
	(void)argc; (void)cols;
	rows->revision          = to_i64(argv[0]);
	rows->default_dn_set_id = to_i64(argv[1]);
	rows->global_plan_id    = to_i64(argv[2]);
	return 0;
}

/* Size, allocate and fill one table. arr/count are the mm_na_rows_t members. */
static switch_status_t load_table(switch_cache_db_handle_t *dbh,
                                  switch_memory_pool_t *pool, load_ctx_t *ctx,
                                  const char *count_sql, const char *select_sql,
                                  size_t elem_size, void **arr, uint32_t *count,
                                  switch_core_db_callback_func_t cb,
                                  char *errbuf, size_t errlen)
{
	char *err = NULL;

	if (count_rows(dbh, count_sql, count, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;

	*arr = *count ? switch_core_alloc(pool, elem_size * *count) : NULL;
	if (*count && !*arr) {
		switch_snprintf(errbuf, errlen, "out of memory allocating %u rows", *count);
		return SWITCH_STATUS_FALSE;
	}
	/* switch_core_alloc already zero-fills; this is belt-and-braces for the
	 * non-empty case. Guarded because memset(NULL, 0, 0) is UB. */
	if (*count) memset(*arr, 0, elem_size * *count);

	ctx->idx = 0;
	if (*count &&
	    switch_cache_db_execute_sql_callback(dbh, select_sql, cb, ctx, &err)
	    != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "select failed: %s", err ? err : "?");
		switch_safe_free(err);
		return SWITCH_STATUS_FALSE;
	}
	switch_safe_free(err);
	return SWITCH_STATUS_SUCCESS;
}

/* " AND dn_set_id IN (1,7,9)", or "" for no filter. Built from the ids of the
 * already-loaded na_dn_set rows so nothing operator-supplied reaches the SQL
 * text. A name that matches no enabled dn-set contributes nothing; the caller
 * (mm_na_index_build_cow) rejects that case with a clearer message. */
static const char *dnset_filter(switch_memory_pool_t *pool, mm_na_rows_t *rows,
                                const char *const *dnsets, uint32_t dnset_count,
                                const char *column)
{
	char *buf;
	size_t used = 0;
	uint32_t i, j;
	int first = 1;

	if (!dnsets || !dnset_count) return "";

	buf = switch_core_alloc(pool, 2048);
	used = (size_t)switch_snprintf(buf, 2048, " AND %s IN (", column);
	for (i = 0; i < dnset_count; i++) {
		for (j = 0; j < rows->dnset_count; j++) {
			if (strcmp(rows->dnsets[j].name, dnsets[i])) continue;
			used += (size_t)switch_snprintf(buf + used, 2048 - used, "%s%lld",
			                                first ? "" : ",",
			                                (long long)rows->dnsets[j].id);
			first = 0;
			break;
		}
	}
	/* An empty IN () is not portable; -1 can never be a real id. */
	if (first) used += (size_t)switch_snprintf(buf + used, 2048 - used, "-1");
	switch_snprintf(buf + used, 2048 - used, ")");
	return buf;
}

switch_status_t mm_na_db_load(const char *dsn, switch_memory_pool_t *pool,
                              const char *const *dnsets, uint32_t dnset_count,
                              mm_na_rows_t **out, char *errbuf, size_t errlen)
{
	switch_cache_db_handle_t *dbh = NULL;
	mm_na_rows_t *rows;
	load_ctx_t ctx;
	char *err = NULL;
	switch_status_t st = SWITCH_STATUS_FALSE;

	if (zstr(dsn)) {
		switch_snprintf(errbuf, errlen, "no dsn configured");
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_get_db_handle_dsn(&dbh, dsn) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cannot open dsn '%s'", dsn);
		return SWITCH_STATUS_FALSE;
	}

	rows = switch_core_alloc(pool, sizeof(*rows));
	memset(rows, 0, sizeof(*rows));
	memset(&ctx, 0, sizeof(ctx));
	ctx.rows = rows;

	if (switch_cache_db_execute_sql_callback(dbh,
	        "SELECT revision, default_dn_set_id, global_plan_id FROM na_config WHERE id = 1",
	        cb_config, rows, &err) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "na_config read failed: %s", err ? err : "?");
		goto done;
	}
	switch_safe_free(err);

	if (!rows->global_plan_id) {
		switch_snprintf(errbuf, errlen, "na_config row missing or global_plan_id unset");
		goto done;
	}

#define LOAD(csql, ssql, type, member, cnt, cb)                                    \
	if (load_table(dbh, pool, &ctx, csql, ssql, sizeof(type),                      \
	               (void **)&rows->member, &rows->cnt, cb, errbuf, errlen)         \
	    != SWITCH_STATUS_SUCCESS) goto done

	LOAD("SELECT COUNT(*) FROM na_dn_set WHERE enabled = 1",
	     "SELECT id, name, plan_id FROM na_dn_set WHERE enabled = 1 ORDER BY id",
	     mm_na_row_dnset_t, dnsets, dnset_count, cb_dnset);

	{
		const char *ef = dnset_filter(pool, rows, dnsets, dnset_count, "dn_set_id");
		const char *af = dnset_filter(pool, rows, dnsets, dnset_count, "e.dn_set_id");
		char c1[2304], s1[2816], c2[2560], s2[2816];

		switch_snprintf(c1, sizeof(c1),
		    "SELECT COUNT(*) FROM na_dn_entry WHERE enabled = 1%s", ef);
		switch_snprintf(s1, sizeof(s1),
		    "SELECT id, dn_set_id, match_type, pattern, range_start, range_end, "
		    "priority, specificity, rewrite_mode, rewrite_tpl, category, tags "
		    "FROM na_dn_entry WHERE enabled = 1%s ORDER BY id", ef);
		LOAD(c1, s1, mm_na_row_entry_t, entries, entry_count, cb_entry);

		switch_snprintf(c2, sizeof(c2),
		    "SELECT COUNT(*) FROM na_dn_entry_attr a JOIN na_dn_entry e "
		    "ON a.entry_id = e.id WHERE e.enabled = 1%s", af);
		switch_snprintf(s2, sizeof(s2),
		    "SELECT a.entry_id, a.akey, a.avalue FROM na_dn_entry_attr a "
		    "JOIN na_dn_entry e ON a.entry_id = e.id WHERE e.enabled = 1%s "
		    "ORDER BY a.entry_id, a.akey", af);
		LOAD(c2, s2, mm_na_row_attr_t, attrs, attr_count, cb_attr);
	}

	LOAD("SELECT COUNT(*) FROM na_plan WHERE enabled = 1",
	     "SELECT id, name, fallback_plan_id FROM na_plan WHERE enabled = 1 ORDER BY id",
	     mm_na_row_plan_t, plans, plan_count, cb_plan);

	LOAD("SELECT COUNT(*) FROM na_plan_rule WHERE enabled = 1",
	     "SELECT id, plan_id, direction, match_mode, match_expr, replace_tpl, "
	     "category, priority, seq FROM na_plan_rule WHERE enabled = 1 "
	     "ORDER BY plan_id, priority DESC, seq",
	     mm_na_row_planrule_t, planrules, planrule_count, cb_planrule);

	LOAD("SELECT COUNT(*) FROM na_pani_rule WHERE enabled = 1",
	     "SELECT id, access_type_re, param, match_re, token_tpl, priority "
	     "FROM na_pani_rule WHERE enabled = 1 ORDER BY priority DESC, id",
	     mm_na_row_pani_t, panis, pani_count, cb_pani);

	LOAD("SELECT COUNT(*) FROM na_location_rule WHERE enabled = 1",
	     "SELECT id, call_source_re, token_re, location, priority "
	     "FROM na_location_rule WHERE enabled = 1 ORDER BY priority DESC, id",
	     mm_na_row_locrule_t, locrules, locrule_count, cb_locrule);

	LOAD("SELECT COUNT(*) FROM na_location_map",
	     "SELECT id, location, dn_set_id FROM na_location_map ORDER BY id",
	     mm_na_row_locmap_t, locmaps, locmap_count, cb_locmap);
#undef LOAD

	*out = rows;
	st = SWITCH_STATUS_SUCCESS;

done:
	switch_safe_free(err);
	switch_cache_db_release_db_handle(&dbh);
	return st;
}

static int cb_revision(void *pArg, int argc, char **argv, char **cols)
{
	int64_t *out = pArg;
	(void)argc; (void)cols;
	*out = to_i64(argv[0]);
	return 0;
}

switch_status_t mm_na_db_revision(const char *dsn, int64_t *out,
                                  char *errbuf, size_t errlen)
{
	switch_cache_db_handle_t *dbh = NULL;
	char *err = NULL;
	switch_status_t st = SWITCH_STATUS_FALSE;

	*out = 0;
	if (zstr(dsn)) {
		switch_snprintf(errbuf, errlen, "no dsn configured");
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_get_db_handle_dsn(&dbh, dsn) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cannot open dsn '%s'", dsn);
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_execute_sql_callback(dbh,
	        "SELECT revision FROM na_config WHERE id = 1",
	        cb_revision, out, &err) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "na_config revision read failed: %s",
		                err ? err : "?");
		goto done;
	}
	st = SWITCH_STATUS_SUCCESS;

done:
	switch_safe_free(err);
	switch_cache_db_release_db_handle(&dbh);
	return st;
}

typedef struct { int64_t min_rev; int have_rows; } minrev_ctx_t;

static int cb_minrev(void *pArg, int argc, char **argv, char **cols)
{
	minrev_ctx_t *c = pArg;
	(void)argc; (void)cols;
	/* MIN() over an empty table is one row of NULL, not zero rows. */
	if (argv[0]) { c->min_rev = to_i64(argv[0]); c->have_rows = 1; }
	return 0;
}

/* argv mapping: 0=revision, 1=scope, 2=scope_key */
static int cb_change(void *pArg, int argc, char **argv, char **cols)
{
	mm_na_scope_set_t *s = pArg;
	(void)argc; (void)cols;
	mm_na_scope_add(s, argv[1], argv[2], to_i64(argv[0]));
	return 0;
}

switch_status_t mm_na_db_changes(const char *dsn, int64_t since,
                                 mm_na_scope_set_t *out,
                                 char *errbuf, size_t errlen)
{
	switch_cache_db_handle_t *dbh = NULL;
	minrev_ctx_t mc;
	char sql[256];
	char *err = NULL;
	switch_status_t st = SWITCH_STATUS_FALSE;

	mm_na_scope_reset(out);
	memset(&mc, 0, sizeof(mc));

	if (zstr(dsn)) {
		switch_snprintf(errbuf, errlen, "no dsn configured");
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_get_db_handle_dsn(&dbh, dsn) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cannot open dsn '%s'", dsn);
		return SWITCH_STATUS_FALSE;
	}

	if (switch_cache_db_execute_sql_callback(dbh,
	        "SELECT MIN(revision) FROM na_change_log",
	        cb_minrev, &mc, &err) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "na_change_log probe failed: %s", err ? err : "?");
		goto done;
	}
	switch_safe_free(err);

	/* No log at all, or a gap below the first revision we still need: the rows
	 * that would have told us what to narrow to no longer exist. Rebuild
	 * everything.
	 *
	 * The first revision we have NOT yet applied is `since + 1`. Narrowing is
	 * safe as long as the log still holds that row and everything above it, i.e.
	 * min_rev <= since + 1. min_rev == since + 1 is the ordinary "one commit
	 * since our last sync" case and MUST narrow -- guarding on min_rev > since
	 * (rather than since + 1) is an off-by-one that promotes every single-change
	 * delta to a full rebuild, making the whole per-dn-set COW path unreachable.
	 * Only min_rev > since + 1 is a genuine gap (rows since+1..min_rev-1 pruned). */
	if (!mc.have_rows || mc.min_rev > since + 1) {
		out->full = 1;
		st = SWITCH_STATUS_SUCCESS;
		goto done;
	}

	/* `since` is our own revision counter, not user input, so interpolating it
	 * is safe and keeps this portable across the three engines' placeholder
	 * syntaxes. */
	switch_snprintf(sql, sizeof(sql),
	                "SELECT revision, scope, scope_key FROM na_change_log "
	                "WHERE revision > %lld ORDER BY revision", (long long)since);

	if (switch_cache_db_execute_sql_callback(dbh, sql, cb_change, out, &err)
	    != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "na_change_log read failed: %s", err ? err : "?");
		goto done;
	}
	st = SWITCH_STATUS_SUCCESS;

done:
	switch_safe_free(err);
	switch_cache_db_release_db_handle(&dbh);
	return st;
}
