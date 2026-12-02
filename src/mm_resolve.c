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

#include "mm_resolve.h"
#include "mm_redis.h"
#include <ctype.h>

static int g_lnp, g_enum, g_wild;

void mm_resolve_note_wildcard(void) { g_wild++; }

/* reduce to [+0-9]; leading '+' kept once (mirrors mm_analysis clean_digits) */
static void digits_only(char *dst, size_t dstlen, const char *src)
{
	size_t di = 0; const char *q;
	for (q = src ? src : ""; *q && di < dstlen - 1; q++) {
		if (*q == '+' && di == 0) dst[di++] = '+';
		else if (isdigit((unsigned char)*q)) dst[di++] = (char)*q;
	}
	dst[di] = '\0';
}

/* empty triggers -> match all; else category in the CSV or number carries the prefix */
static int triggered(const char *cats, const char *prefix, const mm_analysis_result_t *c)
{
	if (zstr(cats) && zstr(prefix)) return 1;
	if (!zstr(cats) && !zstr(c->category)) {
		char hay[160], needle[80];
		switch_snprintf(hay, sizeof(hay), ",%s,", cats);
		switch_snprintf(needle, sizeof(needle), ",%s,", c->category);
		if (strstr(hay, needle)) return 1;
	}
	if (!zstr(prefix) && !strncmp(c->number, prefix, strlen(prefix))) return 1;
	return 0;
}

/* accept only sip:/sips:/tel: with no FreeSWITCH dial-string metacharacters
 * (mirrors prbt_code_safe / contact_normalize_safe trust-boundary handling) */
static int uri_safe(const char *uri)
{
	if (zstr(uri)) return 0;
	if (strncasecmp(uri, "sip:", 4) && strncasecmp(uri, "sips:", 5) && strncasecmp(uri, "tel:", 4)) return 0;
	return uri[strcspn(uri, ",|{}[]<>\\'\" \t\r\n")] == '\0';
}

static int enum_lookup(mm_cfg_gen_t *gen, const char *e164, char *uri, size_t urilen)
{
	char key[384]; char *val = NULL; int i;
	switch_snprintf(key, sizeof(key), "%s:enum:%s", mm_redis_prefix(), e164);
	if (mm_redis_get(key, &val) == SWITCH_STATUS_SUCCESS && !zstr(val)) {
		switch_snprintf(uri, urilen, "%s", val); free(val); return 1;
	}
	switch_safe_free(val);
	for (i = 0; i < gen->identity.enum_count; i++)
		if (!strcmp(gen->identity.enum_map[i].e164, e164)) {
			switch_snprintf(uri, urilen, "%s", gen->identity.enum_map[i].uri); return 1;
		}
	return 0;
}

static int lnp_lookup(mm_cfg_gen_t *gen, const char *e164, char *rn, size_t rnlen)
{
	char key[384]; char *val = NULL; int i;
	switch_snprintf(key, sizeof(key), "%s:lnp:%s", mm_redis_prefix(), e164);
	if (mm_redis_get(key, &val) == SWITCH_STATUS_SUCCESS && !zstr(val)) {
		switch_snprintf(rn, rnlen, "%s", val); free(val); return 1;
	}
	switch_safe_free(val);
	for (i = 0; i < gen->identity.lnp_count; i++)
		if (!strcmp(gen->identity.lnp_map[i].e164, e164)) {
			switch_snprintf(rn, rnlen, "%s", gen->identity.lnp_map[i].rn); return 1;
		}
	return 0;
}

switch_status_t mm_resolve_lnp(mm_cfg_gen_t *gen, const mm_analysis_result_t *callee,
                               int enabled, const char *trig_cat, const char *trig_prefix,
                               mm_resolve_result_t *out)
{
	int external = !strcasecmp(gen->identity.resolve_mode, "external");

	/* LNP: honor an upstream dip (npdi already set), else dip when enabled + triggered */
	if (callee->npdi) {
		out->npdi = 1;
		out->hit_kind = MM_RESOLVE_LNP;   /* carry: upstream dip IS an LNP result */
		switch_snprintf(out->rn, sizeof(out->rn), "%s", callee->lrn);
	} else if (enabled && triggered(trig_cat, trig_prefix, callee)) {
		char rn[MM_NUM], clean[MM_NUM];
		if (external)
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO,
							  "MM_RESOLVE lnp mode=external not-configured, falling back to local\n");
		if (lnp_lookup(gen, callee->number, rn, sizeof(rn))) {
			digits_only(clean, sizeof(clean), rn);
			if (!zstr(clean)) {
				switch_snprintf(out->rn, sizeof(out->rn), "%s", clean);
				out->npdi = 1; out->hit_kind = MM_RESOLVE_LNP; g_lnp++;
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
								  "MM_RESOLVE lnp e164=%s rn=%s\n", callee->number, out->rn);
			} else {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
								  "MM_RESOLVE reject lnp e164=%s unsafe\n", callee->number);
			}
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_resolve_run(mm_cfg_gen_t *gen, const mm_analysis_result_t *callee,
                               mm_resolve_result_t *out)
{
	mm_identity_t *id = &gen->identity;
	int external = !strcasecmp(id->resolve_mode, "external");

	memset(out, 0, sizeof(*out));

	mm_resolve_lnp(gen, callee, id->lnp_enabled, id->lnp_trig_cat, id->lnp_trig_prefix, out);

	/* ENUM: resolve the (possibly post-LNP) E.164 to a routable SIP URI */
	if (id->enum_enabled && triggered(id->enum_trig_cat, id->enum_trig_prefix, callee)) {
		const char *subj = out->rn[0] ? out->rn : callee->number;
		char uri[MM_URI];
		if (external)
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO,
							  "MM_RESOLVE enum mode=external not-configured, falling back to local\n");
		if (enum_lookup(gen, subj, uri, sizeof(uri))) {
			if (uri_safe(uri)) {
				switch_snprintf(out->routed_uri, sizeof(out->routed_uri), "%s", uri);
				out->hit_kind = (out->hit_kind == MM_RESOLVE_LNP) ? MM_RESOLVE_BOTH : MM_RESOLVE_ENUM;
				g_enum++;
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
								  "MM_RESOLVE enum e164=%s uri=%s\n", subj, out->routed_uri);
			} else {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
								  "MM_RESOLVE reject enum e164=%s uri=%s unsafe\n", subj, uri);
			}
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

void mm_resolve_status(mm_cfg_gen_t *gen, switch_stream_handle_t *stream)
{
	stream->write_function(stream,
		"resolve: mode=%s lnp=%d(%d) enum=%d(%d) wildcards=%d orig-lnp=%d splice=%d hits lnp=%d enum=%d wild=%d\n",
		gen->identity.resolve_mode,
		gen->identity.lnp_enabled, gen->identity.lnp_count,
		gen->identity.enum_enabled, gen->identity.enum_count,
		gen->identity.wildcard_count,
		gen->identity.orig_lnp_enabled, gen->identity.orig_lnp_splice_ruri,
		g_lnp, g_enum, g_wild);
}
