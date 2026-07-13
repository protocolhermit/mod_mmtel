#include "mm_charging.h"

static long used_seconds(switch_channel_t *channel)
{
	const char *e = switch_channel_get_variable(channel, "mmtel_answer_epoch");
	long ans = zstr(e) ? 0 : atol(e);
	return ans ? (long)switch_epoch_time_now(NULL) - ans : 0;
}

/* CCR-T via the diameter API command: safe from reporting/non-session contexts,
 * all values passed as avp: overrides so no channel execution is needed. */
static void send_ccr_terminate(switch_channel_t *channel)
{
	switch_stream_handle_t stream = { 0 };
	char args[1024];
	const char *sid = switch_channel_get_variable(channel, "diameter_session_id");
	const char *caller = switch_channel_get_variable(channel, "mmtel_caller_e164");
	const char *seq_s = switch_channel_get_variable(channel, "mmtel_cc_seq");
	long used = used_seconds(channel);

	SWITCH_STANDARD_STREAM(stream);
	switch_snprintf(args, sizeof(args),
		"request app=Ro command=CCR avp:diameter_session_id=%s avp:cc_request_type=3 "
		"avp:cc_request_number=%s avp:cc_used_time=%ld avp:mmtel_caller_e164=%s",
		switch_str_nil(sid), zstr(seq_s) ? "1" : seq_s, used, switch_str_nil(caller));
	switch_api_execute("diameter", args, NULL, &stream);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
					  "MM_CHARGING ccr-t sent used=%ld\n", used);
	switch_safe_free(stream.data);
}

/* CCR-T is sent inline by the route loop once switch_ivr_multi_threaded_bridge returns
 * (the bridge blocks the mmtel session thread until hangup). A state/hangup event hook is
 * unreliable here: signal_bridge clears channel state handlers, and state_run/state_change
 * hooks are not reached for a bypass-media leg parked in the signal bridge. Idempotent via
 * mmtel_ccr_t_sent so a Task-13 quota-timer-initiated hangup can't double-send. */
void mm_charging_stop(switch_core_session_t *session)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);

	if (switch_true(switch_channel_get_variable(channel, "mmtel_charging_started")) &&
		!switch_true(switch_channel_get_variable(channel, "mmtel_ccr_t_sent"))) {
		switch_channel_set_variable(channel, "mmtel_ccr_t_sent", "true");
		switch_scheduler_del_task_group(switch_core_session_get_uuid(session));
		send_ccr_terminate(channel);
	}
}

switch_status_t mm_charging_start(switch_core_session_t *session, mm_cfg_gen_t *gen)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *result, *code;

	switch_channel_set_variable(channel, "cc_request_type", "1");
	switch_channel_set_variable(channel, "cc_request_number", "0");
	switch_channel_set_variable(channel, "mmtel_cc_seq", "1");
	switch_channel_set_variable(channel, "cc_requested_time", "30");
	switch_channel_set_variable(channel, "cc_used_time", NULL);
	switch_channel_set_variable(channel, "mmtel_on_ocs_failure", gen->st.on_ocs_failure);
	switch_core_session_execute_application(session, "diameter_request", "app=Ro command=CCR");

	result = switch_channel_get_variable(channel, "diameter_result");
	code = switch_channel_get_variable(channel, "diameter_result_code");
	if (zstr(result) || strcmp(result, "OK")) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
						  "MM_CHARGING ccr-i failed (result=%s), policy=%s\n",
						  switch_str_nil(result), gen->st.on_ocs_failure);
		return strcasecmp(gen->st.on_ocs_failure, "continue")
			   ? SWITCH_STATUS_FALSE : SWITCH_STATUS_SUCCESS;
	}
	if (!zstr(code) && atoi(code) == 4012) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_CHARGING deny 4012 at ccr-i\n");
		return SWITCH_STATUS_FALSE;
	}
	{
		const char *sid = switch_channel_get_variable(channel, "diameter_avp_Session-Id");
		if (!zstr(sid)) switch_channel_set_variable(channel, "diameter_session_id", sid);
	}
	switch_channel_set_variable(channel, "mmtel_charging_started", "true");
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
		"MM_CHARGING ccr-i ok granted=%s\n",
		switch_str_nil(switch_channel_get_variable(channel,
			"diameter_avp_Multiple-Services-Credit-Control_Granted-Service-Unit_CC-Time")));
	/* Task 13 arms the quota timer here */
	return SWITCH_STATUS_SUCCESS;
}
