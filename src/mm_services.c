#include "mm_services.h"

int mm_services_caller_anonymous(switch_channel_t *channel)
{
	const char *privacy = switch_channel_get_variable(channel, "sip_Privacy");
	if (zstr(privacy)) privacy = switch_channel_get_variable(channel, "sip_h_Privacy");
	const char *from = switch_channel_get_variable(channel, "sip_from_uri");
	const char *cid = switch_channel_get_variable(channel, "caller_id_number");
	const char *pai = switch_channel_get_variable(channel, "mmtel_pai");

	if (!zstr(privacy) && switch_stristr("id", privacy)) return 1;
	if (!zstr(from) && switch_stristr("anonymous", from)) return 1;
	if (!zstr(cid) && switch_stristr("anonymous", cid)) return 1;
	if (!zstr(pai) && switch_stristr("anonymous", pai)) return 1;
	return 0;
}

static int bar_rule_hits(mm_bar_rule_t *r, const char *peer_e164, const char *peer_category,
						 int anonymous)
{
	if (r->anonymous) return anonymous;
	if (r->match[0]) {
		switch_regex_t *re = NULL;
		int ovec[30];
		int n = switch_regex_perform(peer_e164, r->match, &re, ovec, 30);
		switch_regex_safe_free(re);
		return n > 0;
	}
	if (r->category[0]) return !zstr(peer_category) && !strcasecmp(r->category, peer_category);
	return 0;
}

mm_svc_verdict_t mm_services_check_barring(mmtel_session_profile_t *p, int term,
										   const char *peer_e164, const char *peer_category,
										   int caller_anonymous)
{
	mm_bar_rule_t *rules = term ? p->in_bar : p->out_bar;
	int count = term ? p->in_bar_count : p->out_bar_count;
	int active = term ? p->in_bar_active : p->out_bar_active;
	int i;

	if (!active) return MM_SVC_ALLOW;
	for (i = 0; i < count; i++) {
		if (bar_rule_hits(&rules[i], peer_e164, peer_category, caller_anonymous)) {
			return (term && rules[i].anonymous) ? MM_SVC_REJECT_433 : MM_SVC_REJECT_603;
		}
	}
	return MM_SVC_ALLOW;
}

void mm_services_apply_oir(switch_channel_t *channel, mmtel_session_profile_t *p)
{
	if (p->oir_active) switch_channel_set_variable(channel, "mmtel_oir", "1");
}

switch_status_t mm_services_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								  mmtel_session_profile_t *p, mm_analysis_result_t *callee,
								  int term)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	switch_core_session_t *peer = NULL;
	switch_call_cause_t cause = SWITCH_CAUSE_NONE;
	char dialstr[1024];
	const char *oir = switch_channel_get_variable(channel, "mmtel_oir");
	const char *caller_num = switch_channel_get_variable(channel, "mmtel_caller_e164");
	int timeout = gen->st.no_reply_timer;

	(void)p; (void)term;
	switch_channel_set_variable(channel, "bypass_media", "true");
	switch_channel_set_variable(channel, "hangup_after_bridge", "true");
	switch_snprintf(dialstr, sizeof(dialstr),
		"{ignore_early_media=false,origination_caller_id_number=%s%s}sofia/gateway/%s/%s",
		zstr(caller_num) ? "anonymous" : caller_num,
		!zstr(oir) ? ",origination_caller_id_name=Anonymous,sip_h_Privacy=id" : "",
		gen->st.scscf_gateway, callee->number);
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					  "MM_ROUTE target=%s category=%s\n", callee->number, callee->category);
	if (switch_ivr_originate(session, &peer, &cause, dialstr, (uint32_t)timeout,
							 NULL, NULL, NULL, NULL, NULL, SOF_NONE, NULL, NULL) != SWITCH_STATUS_SUCCESS || !peer) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_ROUTE_FAIL cause=%s\n", switch_channel_cause2str(cause));
		switch_channel_hangup(channel, cause);
		return SWITCH_STATUS_FALSE;
	}
	switch_channel_set_variable_printf(channel, "mmtel_answer_epoch", "%ld",
									   (long)switch_epoch_time_now(NULL));
	switch_ivr_multi_threaded_bridge(session, peer, NULL, NULL, NULL);
	switch_core_session_rwunlock(peer);
	return SWITCH_STATUS_SUCCESS;
}
