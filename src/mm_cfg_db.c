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

#include "mm_cfg_db.h"

/* Two passes per table: COUNT(*) to size the array, then SELECT to fill it.
 * Same trade as mm_na_db.c -- one extra round trip per table at load time buys
 * exact allocation with no growth logic, and this runs at startup and reload. */

typedef struct { mm_cfg_rows_t *rows; uint32_t idx; } load_ctx_t;
typedef struct { mm_cfg_row_list_t *arr; uint32_t cap; uint32_t idx; } list_ctx_t;

static void copy_field(char *dst, size_t dstlen, const char *src)
{
	if (!src) { dst[0] = '\0'; return; }
	switch_copy_string(dst, src, dstlen);
}

static int cb_count(void *pArg, int argc, char **argv, char **cols)
{
	uint32_t *n = (uint32_t *)pArg;
	(void)argc; (void)cols;
	*n = argv[0] ? (uint32_t)strtoul(argv[0], NULL, 10) : 0;
	return 0;
}

static int cb_revision(void *pArg, int argc, char **argv, char **cols)
{
	int64_t *out = (int64_t *)pArg;
	(void)argc; (void)cols;
	*out = argv[0] ? strtoll(argv[0], NULL, 10) : 0;
	return 0;
}

/* argv mapping: 0=section, 1=name, 2=value */
static int cb_param(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_cfg_row_param_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->param_count) return 0;
	r = &c->rows->params[c->idx++];
	copy_field(r->section, sizeof(r->section), argv[0]);
	copy_field(r->name,    sizeof(r->name),    argv[1]);
	copy_field(r->value,   sizeof(r->value),   argv[2]);
	return 0;
}

/* argv mapping: 0=section, 1=enabled */
static int cb_section(void *pArg, int argc, char **argv, char **cols)
{
	load_ctx_t *c = pArg;
	mm_cfg_row_section_t *r;
	(void)argc; (void)cols;
	if (c->idx >= c->rows->section_count) return 0;
	r = &c->rows->sections[c->idx++];
	copy_field(r->section, sizeof(r->section), argv[0]);
	r->enabled = argv[1] ? atoi(argv[1]) : 0;
	return 0;
}

/* Generic list callback: argv[0] is seq, argv[1..] are the text columns in the
 * order the SELECT names them. Columns the table does not have stay empty. */
static int cb_list(void *pArg, int argc, char **argv, char **cols)
{
	list_ctx_t *c = pArg;
	mm_cfg_row_list_t *r;
	int i;
	(void)cols;
	if (c->idx >= c->cap) return 0;
	r = &c->arr[c->idx++];
	r->seq = argv[0] ? atoi(argv[0]) : 0;
	for (i = 1; i < argc && i - 1 < MM_CFG_LIST_COLS; i++)
		copy_field(r->col[i - 1], sizeof(r->col[i - 1]), argv[i]);
	return 0;
}

static switch_status_t count_rows(switch_cache_db_handle_t *dbh, const char *sql,
                                  uint32_t *out, char *errbuf, size_t errlen)
{
	char *err = NULL;
	*out = 0;
	if (switch_cache_db_execute_sql_callback(dbh, sql, cb_count, out, &err)
	    != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "count failed: %s", err ? err : "?");
		switch_safe_free(err);
		return SWITCH_STATUS_FALSE;
	}
	switch_safe_free(err);
	return SWITCH_STATUS_SUCCESS;
}

/* Every list table, in mm_cfg_list_id_t order. The SELECT always names seq
 * first so cb_list can stay generic; ORDER BY seq is what makes first-match-
 * wins deterministic for cfg_roaming_visited and cfg_wildcard. */
static const struct { const char *count_sql; const char *select_sql; } LIST_SQL[MM_CFG_LIST_MAX] = {
	[MM_CFG_LIST_EMERG_NUMBER] = {
		"SELECT COUNT(*) FROM cfg_emergency_number",
		"SELECT seq, number FROM cfg_emergency_number ORDER BY seq" },
	[MM_CFG_LIST_PRIORITY_NS] = {
		"SELECT COUNT(*) FROM cfg_priority_namespace",
		"SELECT seq, name FROM cfg_priority_namespace ORDER BY seq" },
	[MM_CFG_LIST_ROAMING_VISITED] = {
		"SELECT COUNT(*) FROM cfg_roaming_visited",
		"SELECT seq, match_expr, policy, route, anchor FROM cfg_roaming_visited ORDER BY seq" },
	[MM_CFG_LIST_LI_ENDPOINT] = {
		"SELECT COUNT(*) FROM cfg_li_endpoint",
		"SELECT seq, name, x2, x3 FROM cfg_li_endpoint ORDER BY seq" },
	[MM_CFG_LIST_ANNOUNCEMENT] = {
		"SELECT COUNT(*) FROM cfg_announcement",
		"SELECT seq, id, file FROM cfg_announcement ORDER BY seq" },
	[MM_CFG_LIST_WILDCARD] = {
		"SELECT COUNT(*) FROM cfg_wildcard",
		"SELECT seq, match_expr, impu FROM cfg_wildcard ORDER BY seq" },
	[MM_CFG_LIST_LNP_MAP] = {
		"SELECT COUNT(*) FROM cfg_lnp_map",
		"SELECT seq, e164, rn FROM cfg_lnp_map ORDER BY seq" },
	[MM_CFG_LIST_ENUM_MAP] = {
		"SELECT COUNT(*) FROM cfg_enum_map",
		"SELECT seq, e164, uri FROM cfg_enum_map ORDER BY seq" },
	[MM_CFG_LIST_STIR_CERT] = {
		"SELECT COUNT(*) FROM cfg_stir_cert",
		"SELECT seq, x5u, file FROM cfg_stir_cert ORDER BY seq" },
	[MM_CFG_LIST_IMSSF_TRIGGER] = {
		"SELECT COUNT(*) FROM cfg_imssf_trigger",
		"SELECT 0, dp FROM cfg_imssf_trigger ORDER BY dp" },
	/* cols: 0=point 1=driver 2=url 3=vendor ; ints ride in seq-adjacent
	 * params read separately. Four text columns is the shape limit
	 * (MM_CFG_LIST_COLS), so the numeric knobs are packed into col[3] as a
	 * colon-joined tuple rather than widening the row for one table. */
	[MM_CFG_LIST_HOOK] = {
		"SELECT COUNT(*) FROM cfg_hook",
		"SELECT rowid, point, driver, url, "
		"vendor||':'||enabled||':'||timeout_ms||':'||connect_timeout_ms||':'||"
		"fail_policy||':'||fail_code||':'||breaker_threshold||':'||"
		"breaker_cooldown_secs||':'||max_response_bytes||':'||header_allowlist "
		"FROM cfg_hook ORDER BY point" },
};

/* Human-readable table names for the cap error message. Same order. */
static const char *LIST_NAME[MM_CFG_LIST_MAX] = {
	"cfg_emergency_number", "cfg_priority_namespace", "cfg_roaming_visited",
	"cfg_li_endpoint", "cfg_announcement", "cfg_wildcard",
	"cfg_lnp_map", "cfg_enum_map", "cfg_stir_cert", "cfg_imssf_trigger",
	"cfg_hook"
};

switch_status_t mm_cfg_db_revision(const char *dsn, int64_t *out,
                                   char *errbuf, size_t errlen)
{
	switch_cache_db_handle_t *dbh = NULL;
	char *err = NULL;
	switch_status_t st = SWITCH_STATUS_FALSE;

	*out = 0;
	if (zstr(dsn)) {
		switch_snprintf(errbuf, errlen, "no config dsn configured");
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_get_db_handle_dsn(&dbh, dsn) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cannot open config dsn '%s'", dsn);
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_execute_sql_callback(dbh,
	        "SELECT revision FROM cfg_config WHERE id = 1",
	        cb_revision, out, &err) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cfg_config revision read failed: %s",
		                err ? err : "?");
		goto done;
	}
	st = SWITCH_STATUS_SUCCESS;

done:
	switch_safe_free(err);
	switch_cache_db_release_db_handle(&dbh);
	return st;
}

switch_status_t mm_cfg_db_load(const char *dsn, switch_memory_pool_t *pool,
                               mm_cfg_rows_t *out, char *errbuf, size_t errlen)
{
	switch_cache_db_handle_t *dbh = NULL;
	char *err = NULL;
	switch_status_t st = SWITCH_STATUS_FALSE;
	load_ctx_t ctx;
	int i;

	memset(out, 0, sizeof(*out));
	errbuf[0] = '\0';

	if (zstr(dsn)) {
		switch_snprintf(errbuf, errlen, "no config dsn configured");
		return SWITCH_STATUS_FALSE;
	}
	if (switch_cache_db_get_db_handle_dsn(&dbh, dsn) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cannot open config dsn '%s'", dsn);
		return SWITCH_STATUS_FALSE;
	}

	if (switch_cache_db_execute_sql_callback(dbh,
	        "SELECT revision FROM cfg_config WHERE id = 1",
	        cb_revision, &out->revision, &err) != SWITCH_STATUS_SUCCESS) {
		switch_snprintf(errbuf, errlen, "cfg_config read failed: %s", err ? err : "?");
		goto done;
	}
	switch_safe_free(err);

	ctx.rows = out;

	if (count_rows(dbh, "SELECT COUNT(*) FROM cfg_param",
	               &out->param_count, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		goto done;
	if (out->param_count) {
		out->params = switch_core_alloc(pool, sizeof(*out->params) * out->param_count);
		if (!out->params) {
			switch_snprintf(errbuf, errlen, "out of memory allocating %u cfg_param rows",
			                out->param_count);
			goto done;
		}
		memset(out->params, 0, sizeof(*out->params) * out->param_count);
		ctx.idx = 0;
		if (switch_cache_db_execute_sql_callback(dbh,
		        "SELECT section, name, value FROM cfg_param",
		        cb_param, &ctx, &err) != SWITCH_STATUS_SUCCESS) {
			switch_snprintf(errbuf, errlen, "cfg_param select failed: %s", err ? err : "?");
			goto done;
		}
		switch_safe_free(err);
	}

	if (count_rows(dbh, "SELECT COUNT(*) FROM cfg_section",
	               &out->section_count, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		goto done;
	if (out->section_count) {
		out->sections = switch_core_alloc(pool, sizeof(*out->sections) * out->section_count);
		if (!out->sections) {
			switch_snprintf(errbuf, errlen, "out of memory allocating %u cfg_section rows",
			                out->section_count);
			goto done;
		}
		memset(out->sections, 0, sizeof(*out->sections) * out->section_count);
		ctx.idx = 0;
		if (switch_cache_db_execute_sql_callback(dbh,
		        "SELECT section, enabled FROM cfg_section",
		        cb_section, &ctx, &err) != SWITCH_STATUS_SUCCESS) {
			switch_snprintf(errbuf, errlen, "cfg_section select failed: %s", err ? err : "?");
			goto done;
		}
		switch_safe_free(err);
	}

	for (i = 0; i < MM_CFG_LIST_MAX; i++) {
		list_ctx_t lc;
		if (count_rows(dbh, LIST_SQL[i].count_sql,
		               &out->list_count[i], errbuf, errlen) != SWITCH_STATUS_SUCCESS)
			goto done;
		if (!out->list_count[i]) continue;

		out->lists[i] = switch_core_alloc(pool,
		                                  sizeof(mm_cfg_row_list_t) * out->list_count[i]);
		if (!out->lists[i]) {
			switch_snprintf(errbuf, errlen, "out of memory allocating %u %s rows",
			                out->list_count[i], LIST_NAME[i]);
			goto done;
		}
		memset(out->lists[i], 0, sizeof(mm_cfg_row_list_t) * out->list_count[i]);

		lc.arr = out->lists[i];
		lc.cap = out->list_count[i];
		lc.idx = 0;
		if (switch_cache_db_execute_sql_callback(dbh, LIST_SQL[i].select_sql,
		        cb_list, &lc, &err) != SWITCH_STATUS_SUCCESS) {
			switch_snprintf(errbuf, errlen, "%s select failed: %s",
			                LIST_NAME[i], err ? err : "?");
			goto done;
		}
		switch_safe_free(err);
	}
	st = SWITCH_STATUS_SUCCESS;

done:
	switch_safe_free(err);
	switch_cache_db_release_db_handle(&dbh);
	return st;
}

const char *mm_cfg_str(const mm_cfg_rows_t *r, const char *section,
                       const char *name, const char *dflt)
{
	uint32_t i;
	if (!r) return dflt;
	for (i = 0; i < r->param_count; i++) {
		if (!strcasecmp(r->params[i].section, section) &&
		    !strcasecmp(r->params[i].name, name))
			return r->params[i].value;
	}
	return dflt;
}

int mm_cfg_int(const mm_cfg_rows_t *r, const char *section,
               const char *name, int dflt)
{
	const char *v = mm_cfg_str(r, section, name, NULL);
	return v ? atoi(v) : dflt;
}

int mm_cfg_bool(const mm_cfg_rows_t *r, const char *section,
                const char *name, int dflt)
{
	const char *v = mm_cfg_str(r, section, name, NULL);
	return v ? switch_true(v) : dflt;
}

int mm_cfg_section_on(const mm_cfg_rows_t *r, const char *section)
{
	uint32_t i;
	if (!r) return 0;
	for (i = 0; i < r->section_count; i++) {
		if (!strcasecmp(r->sections[i].section, section))
			return r->sections[i].enabled ? 1 : 0;
	}
	return 0;   /* never provisioned == the XML element was omitted */
}

switch_status_t mm_cfg_list_cap(const mm_cfg_rows_t *r, mm_cfg_list_id_t id,
                                uint32_t cap, char *errbuf, size_t errlen)
{
	if (r->list_count[id] > cap) {
		switch_snprintf(errbuf, errlen, "%s: %u rows exceeds cap of %u",
		                LIST_NAME[id], r->list_count[id], cap);
		return SWITCH_STATUS_FALSE;
	}
	return SWITCH_STATUS_SUCCESS;
}
