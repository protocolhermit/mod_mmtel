#include "mm_services.h"

int mm_services_caller_anonymous(switch_channel_t *channel)
{
	const char *privacy = switch_channel_get_variable(channel, "sip_h_Privacy");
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
