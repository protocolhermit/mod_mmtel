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

#include "mm_profile.h"
#include "mm_identity.h"
#include "mm_redis.h"
#include "mm_resolve.h"
#include <ctype.h>

static int wildcard_canon(mm_cfg_gen_t *gen, const char *impu, char *canon, size_t canonlen)
{
	int i, ovec[30];
	for (i = 0; i < gen->identity.wildcard_count; i++) {
		switch_regex_t *re = NULL;
		int n = switch_regex_perform(impu, gen->identity.wildcards[i].match, &re, ovec, 30);
		switch_regex_safe_free(re);
		if (n > 0) { switch_snprintf(canon, canonlen, "%s", gen->identity.wildcards[i].impu); return 1; }
	}
	return 0;
}

/* Redis cache -> Sh UDR -> parse -> cache, for one profile key. Fills out (out->found
 * reflects whether a profile was obtained). Never applies on-hss-failure policy. */
static void fetch_profile(switch_core_session_t *session, mm_cfg_gen_t *gen,
                          const char *key_impu, mmtel_session_profile_t *out)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	char key[384];
	char *cached = NULL;

	memset(out, 0, sizeof(*out));
	switch_snprintf(key, sizeof(key), "%s:prof:%s", mm_redis_prefix(), key_impu);
	if (mm_redis_get(key, &cached) == SWITCH_STATUS_SUCCESS) {
		switch_status_t st = mm_profile_parse(cached, out);
		free(cached);
		if (st == SWITCH_STATUS_SUCCESS) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
							  "mmtel: profile cache hit %s\n", key_impu);
			return;
		}
		mm_redis_del(key);   /* evict corrupt/malformed cached XML so next call goes to Sh */
	}
	switch_channel_set_variable(channel, "mmtel_impu", key_impu);
	switch_core_session_execute_application(session, "diameter_request", "app=Sh command=UDR");
	{
		const char *result = switch_channel_get_variable(channel, "diameter_result");
		const char *code = switch_channel_get_variable(channel, "diameter_result_code");
		const char *data = mm_profile_user_data(channel);
		if (!zstr(result) && !strcmp(result, "OK") && !zstr(code) && atoi(code) == 2001 && !zstr(data)) {
			if (mm_profile_parse(data, out) == SWITCH_STATUS_SUCCESS) {
				mm_redis_setex(key, gen->st.profile_cache_ttl, data);
				return;
			}
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
							  "mmtel: malformed profile XML for %s, using empty profile\n", key_impu);
		} else {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
							  "mmtel: Sh fetch failed for %s (result=%s code=%s)\n",
							  key_impu, result ? result : "-", code ? code : "-");
		}
	}
	memset(out, 0, sizeof(*out));   /* empty profile */
}

const char *mm_profile_user_data(switch_channel_t *channel)
{
	const char *d = switch_channel_get_variable(channel, "diameter_avp_User-Data");
	return zstr(d) ? switch_channel_get_variable(channel, "diameter_avp_User-Data-29.329") : d;
}

void mm_profile_canonicalize_impu(const char *in, char *out, size_t outlen)
{
	char buf[256], norm[256];
	char *p, *start;

	switch_snprintf(buf, sizeof(buf), "%s", in ? in : "");
	start = buf;
	if ((p = strchr(start, '<'))) start = p + 1;
	if ((p = strchr(start, '>'))) *p = '\0';
	if ((p = strchr(start, ';'))) *p = '\0';
	for (p = start; *p; p++) *p = (char)tolower((unsigned char)*p);

	/* A username-based IMPU (e.g. "sip:alice@domain") passes through mm_identity_e164_normalize
	 * untouched -- only a tel-number-shaped user-part gets E.164-normalized, so two PAI
	 * captures of the same subscriber's C-MSISDN (differing only in spacing/dashes/"00" vs
	 * "+") hash to the same anchor-table key. */
	mm_identity_e164_normalize(start, norm, sizeof(norm));
	switch_snprintf(out, outlen, "%s", norm);
}

static void parse_one_rule_cond(switch_xml_t rule, mm_bar_rule_t *r)
{
	switch_xml_t cond, m;
	memset(r, 0, sizeof(*r));
	if ((cond = switch_xml_child(rule, "conditions"))) {
		if (switch_xml_child(cond, "anonymous")) r->anonymous = 1;
		if ((m = switch_xml_child(cond, "match")) && !zstr(m->txt)) switch_set_string(r->match, m->txt);
		if ((m = switch_xml_child(cond, "category")) && !zstr(m->txt)) switch_set_string(r->category, m->txt);
	}
}

static void parse_bar_rules(switch_xml_t node, mm_bar_rule_t *rules, int *count, int max)
{
	switch_xml_t rule;
	for (rule = switch_xml_child(node, "rule"); rule && *count < max; rule = rule->next) {
		parse_one_rule_cond(rule, &rules[(*count)++]);
	}
}

/* Depth-first search for a node named `name` anywhere under (and including) `node`,
 * tolerating a namespace prefix ("prefix:name") on any ancestor or on the match itself.
 * Lets mm_profile_parse() find <simservs> whether it's the bare document root (today's
 * test HSS) or nested inside a TS 29.328 <Sh-Data><RepositoryData><ServiceData> envelope,
 * namespaced or not, at any depth -- see docs/HSS_UDA_MMTEL_XML.md sec 1. */
static switch_xml_t find_elem(switch_xml_t node, const char *name)
{
	switch_xml_t child, found;
	const char *colon, *local;

	if (!node) return NULL;
	colon = strrchr(node->name, ':');
	local = colon ? colon + 1 : node->name;
	if (!strcmp(local, name)) return node;
	for (child = node->child; child; child = child->ordered) {
		if ((found = find_elem(child, name))) return found;
	}
	return NULL;
}

switch_status_t mm_profile_parse(const char *xml_str, mmtel_session_profile_t *out)
{
	switch_xml_t root, simservs, node, rule, tgt, tmr;

	memset(out, 0, sizeof(*out));
	if (zstr(xml_str) || !(root = switch_xml_parse_str_dynamic((char *)xml_str, SWITCH_TRUE))) {
		return SWITCH_STATUS_FALSE;
	}
	simservs = find_elem(root, "simservs");
	if (!simservs) {
		simservs = root;   /* unchanged fallback: root already IS (or stands in for) the body */
	} else if (simservs != root) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG,
						  "mmtel: unwrapped <simservs> from envelope root <%s>\n", root->name);
	}
	out->found = 1;
	if ((node = switch_xml_child(simservs, "call-source")) && !zstr(node->txt)) {
		switch_set_string(out->call_source, node->txt);
	}
	if ((node = switch_xml_child(simservs, "originating-identity-presentation-restriction")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->oir_active = 1;
	}
	if ((node = switch_xml_child(simservs, "communication-diversion")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		for (rule = switch_xml_child(node, "rule"); rule; rule = rule->next) {
			switch_xml_t cond = switch_xml_child(rule, "conditions");
			const char *target = (tgt = switch_xml_child(rule, "target")) ? tgt->txt : NULL;
			if (zstr(target)) continue;
			if (cond && switch_xml_child(cond, "busy")) {
				out->cfb_active = 1;
				switch_set_string(out->cfb_target, target);
			} else if (cond && switch_xml_child(cond, "no-answer")) {
				out->cfnr_active = 1;
				switch_set_string(out->cfnr_target, target);
				if ((tmr = switch_xml_child(rule, "no-reply-timer")) && !zstr(tmr->txt)) {
					out->cfnr_timer = atoi(tmr->txt);
				}
			} else if (cond && switch_xml_child(cond, "not-reachable")) {
				out->cfnrc_active = 1;
				switch_set_string(out->cfnrc_target, target);
			} else {
				out->cfu_active = 1;
				switch_set_string(out->cfu_target, target);
			}
		}
	}
	if ((node = switch_xml_child(simservs, "incoming-communication-barring")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->in_bar_active = 1;
		parse_bar_rules(node, out->in_bar, &out->in_bar_count, MM_BAR_MAX);
	}
	if ((node = switch_xml_child(simservs, "outgoing-communication-barring")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->out_bar_active = 1;
		parse_bar_rules(node, out->out_bar, &out->out_bar_count, MM_BAR_MAX);
	}
	if ((node = switch_xml_child(simservs, "communication-waiting")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->cw_active = 1;
	}
	if ((node = switch_xml_child(simservs, "roaming-allowed")) &&
		!switch_true(switch_xml_attr_soft(node, "active")))
		out->roaming_suppressed = 1;   /* present + inactive suppresses LBO/TRF; absent = allowed */
	if ((node = switch_xml_child(simservs, "advice-of-charge")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t t = switch_xml_child(node, "type");
		out->aoc_active = 1;
		switch_set_string(out->aoc_type, (t && !zstr(t->txt)) ? t->txt : "all");
	}
	if ((node = switch_xml_child(simservs, "srvcc")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->srvcc_eligible = 1;
	if ((node = switch_xml_child(simservs, "terminating-identity-presentation-restriction")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->tir_active = 1;
	if ((node = switch_xml_child(simservs, "terminating-identity-presentation")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->tip_subscribed = 1;
	if ((node = switch_xml_child(simservs, "explicit-communication-transfer")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->ect_allowed = 1;
	if ((node = switch_xml_child(simservs, "personal-ringback")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t code = switch_xml_child(node, "media-code");
		out->prbt_active = 1;
		if (code && !zstr(code->txt)) switch_set_string(out->prbt_code, code->txt);
	}
	if ((node = switch_xml_child(simservs, "network-ringback")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->network_ringback = 1;
	if ((node = switch_xml_child(simservs, "camel-subscription-info")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t sk = switch_xml_child(node, "service-key");
		out->camel_active = 1;
		if (sk && !zstr(sk->txt)) switch_set_string(out->camel_service_key, sk->txt);
	}
	if ((node = switch_xml_child(simservs, "communication-hold")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->hold_subscribed = 1;
	if ((node = switch_xml_child(simservs, "flexible-alerting")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t t; size_t u = 0;
		out->fa_active = 1;
		out->fa_targets[0] = '\0';
		for (t = switch_xml_child(node, "target"); t && out->fa_count < MM_BAR_MAX; t = t->next) {
			size_t remain, needed;
			if (zstr(t->txt)) continue;
			remain = sizeof(out->fa_targets) - u;
			needed = strlen(t->txt) + (out->fa_count ? 1 : 0);   /* +1 for the leading comma separator */
			if (needed >= remain) break;   /* wouldn't fit (remain must also cover the trailing NUL) */
			u += (size_t)switch_snprintf(out->fa_targets + u, remain, "%s%s", out->fa_count ? "," : "", t->txt);
			out->fa_count++;
		}
	}
	if ((node = switch_xml_child(simservs, "malicious-communication-identification")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->mcid_active = 1;
	if ((node = switch_xml_child(simservs, "customized-alerting-tone")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t crule, tone;
		out->cat_active = 1;
		for (crule = switch_xml_child(node, "rule"); crule && out->cat_count < MM_BAR_MAX; crule = crule->next) {
			parse_one_rule_cond(crule, &out->cat_rules[out->cat_count]);
			tone = switch_xml_child(crule, "tone");
			switch_set_string(out->cat_tones[out->cat_count], (tone && !zstr(tone->txt)) ? tone->txt : "");
			out->cat_count++;
		}
	}
	if ((node = switch_xml_child(simservs, "closed-user-group")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t gid = switch_xml_child(node, "group-id");
		out->cug_active = 1;
		out->cug_outgoing_access = switch_true(switch_xml_attr_soft(node, "outgoing-access"));
		if (gid && !zstr(gid->txt)) switch_set_string(out->cug_group_id, gid->txt);
	}
	if ((node = switch_xml_child(simservs, "completion-of-communication-on-busy-subscriber")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->ccbs_active = 1;
	if ((node = switch_xml_child(simservs, "completion-of-communication-on-no-reply")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->ccnr_active = 1;
	switch_xml_free(root);
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_profile_get(switch_core_session_t *session, mm_cfg_gen_t *gen,
							   const char *impu, mmtel_session_profile_t *out)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *policy = gen->st.on_hss_failure;
	const char *override = switch_channel_get_variable(channel, "mmtel_on_hss_failure");
	if (!zstr(override)) policy = override;

	fetch_profile(session, gen, impu, out);

	if (!out->found) {
		char canon[256];
		if (wildcard_canon(gen, impu, canon, sizeof(canon))) {
			mmtel_session_profile_t wp;
			fetch_profile(session, gen, canon, &wp);
			if (wp.found) {
				char ckey[384], ekey[384]; char *raw = NULL;
				*out = wp;
				switch_channel_set_variable(channel, "mmtel_wildcard_impu", canon);
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
								  "MM_WILDCARD impu=%s served=%s\n", canon, impu);
				mm_resolve_note_wildcard();
				/* alias-cache the enterprise profile under the exact IMPU key so the next
				 * call to this number is a direct cache hit (no repeat exact-miss UDR).
				 * ponytail: best-effort — the canonical entry may be evicted between the
				 * fetch and the re-GET; if the write fails the next call re-wildcards. */
				switch_snprintf(ckey, sizeof(ckey), "%s:prof:%s", mm_redis_prefix(), canon);
				switch_snprintf(ekey, sizeof(ekey), "%s:prof:%s", mm_redis_prefix(), impu);
				if (mm_redis_get(ckey, &raw) == SWITCH_STATUS_SUCCESS && !zstr(raw))
					mm_redis_setex(ekey, gen->st.profile_cache_ttl, raw);
				switch_safe_free(raw);
			}
		}
	}

	if (!out->found && !strcasecmp(policy, "reject")) return SWITCH_STATUS_FALSE;
	return SWITCH_STATUS_SUCCESS;
}
