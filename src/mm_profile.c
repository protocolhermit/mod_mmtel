#include "mm_profile.h"
#include "mm_redis.h"
#include <ctype.h>

void mm_profile_canonicalize_impu(const char *in, char *out, size_t outlen)
{
	char buf[256];
	char *p, *start;

	switch_snprintf(buf, sizeof(buf), "%s", in ? in : "");
	start = buf;
	if ((p = strchr(start, '<'))) start = p + 1;
	if ((p = strchr(start, '>'))) *p = '\0';
	if ((p = strchr(start, ';'))) *p = '\0';
	for (p = start; *p; p++) *p = (char)tolower((unsigned char)*p);
	switch_snprintf(out, outlen, "%s", start);
}

static void parse_bar_rules(switch_xml_t node, mm_bar_rule_t *rules, int *count, int max)
{
	switch_xml_t rule, cond, m;
	for (rule = switch_xml_child(node, "rule"); rule && *count < max; rule = rule->next) {
		mm_bar_rule_t *r = &rules[(*count)++];
		memset(r, 0, sizeof(*r));
		if ((cond = switch_xml_child(rule, "conditions"))) {
			if (switch_xml_child(cond, "anonymous")) r->anonymous = 1;
			if ((m = switch_xml_child(cond, "match")) && !zstr(m->txt)) switch_set_string(r->match, m->txt);
			if ((m = switch_xml_child(cond, "category")) && !zstr(m->txt)) switch_set_string(r->category, m->txt);
		}
	}
}

switch_status_t mm_profile_parse(const char *xml_str, mmtel_session_profile_t *out)
{
	switch_xml_t root, node, rule, tgt, tmr;

	memset(out, 0, sizeof(*out));
	if (zstr(xml_str) || !(root = switch_xml_parse_str_dynamic((char *)xml_str, SWITCH_TRUE))) {
		return SWITCH_STATUS_FALSE;
	}
	out->found = 1;
	if ((node = switch_xml_child(root, "call-source")) && !zstr(node->txt)) {
		switch_set_string(out->call_source, node->txt);
	}
	if ((node = switch_xml_child(root, "originating-identity-presentation-restriction")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->oir_active = 1;
	}
	if ((node = switch_xml_child(root, "communication-diversion")) &&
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
	if ((node = switch_xml_child(root, "incoming-communication-barring")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->in_bar_active = 1;
		parse_bar_rules(node, out->in_bar, &out->in_bar_count, MM_BAR_MAX);
	}
	if ((node = switch_xml_child(root, "outgoing-communication-barring")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->out_bar_active = 1;
		parse_bar_rules(node, out->out_bar, &out->out_bar_count, MM_BAR_MAX);
	}
	if ((node = switch_xml_child(root, "communication-waiting")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		out->cw_active = 1;
	}
	if ((node = switch_xml_child(root, "advice-of-charge")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t t = switch_xml_child(node, "type");
		out->aoc_active = 1;
		switch_set_string(out->aoc_type, (t && !zstr(t->txt)) ? t->txt : "all");
	}
	if ((node = switch_xml_child(root, "srvcc")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->srvcc_eligible = 1;
	if ((node = switch_xml_child(root, "terminating-identity-presentation-restriction")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->tir_active = 1;
	if ((node = switch_xml_child(root, "terminating-identity-presentation")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->tip_subscribed = 1;
	if ((node = switch_xml_child(root, "explicit-communication-transfer")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->ect_allowed = 1;
	if ((node = switch_xml_child(root, "personal-ringback")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) {
		switch_xml_t code = switch_xml_child(node, "media-code");
		out->prbt_active = 1;
		if (code && !zstr(code->txt)) switch_set_string(out->prbt_code, code->txt);
	}
	if ((node = switch_xml_child(root, "network-ringback")) &&
		switch_true(switch_xml_attr_soft(node, "active"))) out->network_ringback = 1;
	switch_xml_free(root);
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_profile_get(switch_core_session_t *session, mm_cfg_gen_t *gen,
							   const char *impu, mmtel_session_profile_t *out)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	char key[384];
	char *cached = NULL;
	const char *policy = gen->st.on_hss_failure;
	const char *override = switch_channel_get_variable(channel, "mmtel_on_hss_failure");

	if (!zstr(override)) policy = override;
	memset(out, 0, sizeof(*out));
	switch_snprintf(key, sizeof(key), "%s:prof:%s", mm_redis_prefix(), impu);
	if (mm_redis_get(key, &cached) == SWITCH_STATUS_SUCCESS) {
		switch_status_t st = mm_profile_parse(cached, out);
		free(cached);
		if (st == SWITCH_STATUS_SUCCESS) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
							  "mmtel: profile cache hit %s\n", impu);
			return SWITCH_STATUS_SUCCESS;
		}
		mm_redis_del(key);   /* evict corrupt/malformed cached XML so next call goes to Sh */
	}
	switch_channel_set_variable(channel, "mmtel_impu", impu);
	switch_core_session_execute_application(session, "diameter_request", "app=Sh command=UDR");
	{
		const char *result = switch_channel_get_variable(channel, "diameter_result");
		const char *code = switch_channel_get_variable(channel, "diameter_result_code");
		const char *data = switch_channel_get_variable(channel, "diameter_avp_User-Data");
		if (!zstr(result) && !strcmp(result, "OK") && !zstr(code) && atoi(code) == 2001 && !zstr(data)) {
			if (mm_profile_parse(data, out) == SWITCH_STATUS_SUCCESS) {
				mm_redis_setex(key, gen->st.profile_cache_ttl, data);
				return SWITCH_STATUS_SUCCESS;
			}
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
							  "mmtel: malformed profile XML for %s, using empty profile\n", impu);
		} else {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
							  "mmtel: Sh fetch failed for %s (result=%s code=%s)\n",
							  impu, result ? result : "-", code ? code : "-");
		}
	}
	memset(out, 0, sizeof(*out));
	if (!strcasecmp(policy, "reject")) return SWITCH_STATUS_FALSE;
	return SWITCH_STATUS_SUCCESS;
}
