#include "mm_supp.h"

int mm_supp_is_conf(mm_cfg_gen_t *gen, const char *req_uri)
{
	switch_regex_t *re = NULL;
	int ovec[6], n;
	if (zstr(gen->st.conf_factory_match) || zstr(req_uri)) return 0;
	n = switch_regex_perform(req_uri, gen->st.conf_factory_match, &re, ovec, 6);
	switch_regex_safe_free(re);
	return n > 0;
}

switch_status_t mm_supp_conf_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								   const char *callee_raw)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	char room[160], app[224], user[96];
	const char *p, *at;

	/* Room named by the factory URI user-part: all callers to the same factory URI land in
	 * one ad-hoc room. ponytail: real CONF (TS 24.605) allocates a unique conference per
	 * factory invocation and hands its URI back — that needs dialog state; the interim local
	 * mode names the room by the factory user-part, which is enough to mix ad-hoc callers. */
	p = callee_raw;
	if (!strncasecmp(p, "sip:", 4)) p += 4;
	at = strchr(p, '@');
	switch_snprintf(user, sizeof(user), "%.*s", at ? (int)(at - p) : (int)strlen(p), p);
	switch_snprintf(room, sizeof(room), "%s%s", gen->st.conf_room_prefix, user);

	switch_channel_set_variable(channel, "bypass_media", "false");   /* CONF anchors media */
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					  "MM_CONF room=%s user=%s mode=%s\n", room, user, gen->st.conf_mode);

	if (!strcasecmp(gen->st.conf_mode, "local")) {
		switch_snprintf(app, sizeof(app), "%s@default", room);
		switch_core_session_execute_application(session, "conference", app);
		return SWITCH_STATUS_SUCCESS;
	}
	/* mode=mrfp: external MRFP routing lands here in the MRFP sub-project */
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
					  "MM_CONF mode=mrfp not available yet\n");
	switch_channel_hangup(channel, SWITCH_CAUSE_FACILITY_NOT_IMPLEMENTED);
	return SWITCH_STATUS_FALSE;
}
