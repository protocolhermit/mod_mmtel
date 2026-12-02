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

#include "mm_charging.h"
#include "mm_pcv.h"
#include "mm_ocs_result.h"

/* All quota supervision tasks share one scheduler group so mm_charging_shutdown() can cancel
 * every pending mm_quota_fire before the module unloads (a pending task firing after unload
 * dereferences an unmapped function pointer -> SIGSEGV). Per-call cancellation is unnecessary:
 * mm_quota_fire self-terminates (session-gone / channel-down / ccr-t-sent guards below). */
#define MM_QUOTA_GROUP "mmtel_quota"

/* Process-global hit counter (reset per process), same pattern as mm_emerg.c's g_emerg_hits. */
static volatile uint32_t g_mps_charging_exempt = 0;
void mm_charging_counts(uint32_t *mps_exempt)
{
	if (mps_exempt) *mps_exempt = g_mps_charging_exempt;
}

static long used_seconds(switch_channel_t *channel);
static void mm_quota_arm(const char *uuid, int seconds);

/* Charging supervision tick (~1s). Issues CCR-Update when the granted credit window
 * (mmtel_quota_expiry) elapses, and hangs the call up on a 4012/zero-grant cutoff. It does
 * NOT send CCR-Terminate — that is driven by mm_charging_on_hangup (CHANNEL_HANGUP_COMPLETE);
 * the tick just stops re-arming once the leg is gone. */
static void mm_quota_fire(switch_scheduler_task_t *task)
{
	const char *uuid = (const char *)task->cmd_arg;
	switch_core_session_t *session;
	switch_channel_t *channel;
	long now = (long)switch_epoch_time_now(NULL);
	const char *exp_s;
	long expiry;

	if (!(session = switch_core_session_locate(uuid))) return;   /* call gone: CCR-T handled by
																  * the CHANNEL_HANGUP_COMPLETE event */
	channel = switch_core_session_get_channel(session);
	if (!switch_channel_up(channel)) {                           /* hanging up: stop, do not re-arm */
		switch_core_session_rwunlock(session);
		return;
	}
	if (switch_true(switch_channel_get_variable(channel, "mmtel_ccr_t_sent"))) {
		switch_core_session_rwunlock(session);   /* CCR-T already sent; no CCR-U after terminate */
		return;
	}

	exp_s = switch_channel_get_variable(channel, "mmtel_quota_expiry");
	expiry = zstr(exp_s) ? 0 : atol(exp_s);
	if (expiry > 0 && now >= expiry) {              /* granted window elapsed: CCR-Update */
		switch_stream_handle_t stream = { 0 };
		char args[1024];
		const char *sid = switch_channel_get_variable(channel, "diameter_session_id");
		const char *caller = switch_channel_get_variable(channel, "mmtel_caller_e164");
		const char *seq_s = switch_channel_get_variable(channel, "mmtel_cc_seq");
		const char *policy = switch_channel_get_variable(channel, "mmtel_on_ocs_failure");
		int seq = zstr(seq_s) ? 1 : atoi(seq_s);
		int granted = 0, deny = 0;
		mm_ocs_class_t uqclass;
		long used = used_seconds(channel);   /* consumed in this interval, before advancing the window */
		char *out;

		switch_channel_set_variable_printf(channel, "mmtel_cc_seq", "%d", seq + 1);
		switch_channel_set_variable_printf(channel, "mmtel_used_baseline", "%ld", now);  /* next interval starts now */
		SWITCH_STANDARD_STREAM(stream);
		switch_snprintf(args, sizeof(args),
			"request app=Ro command=CCR avp:diameter_session_id=%s avp:cc_request_type=2 "
			"avp:cc_request_number=%d avp:cc_requested_time=30 avp:cc_used_time=%ld avp:mmtel_caller_e164=%s",
			switch_str_nil(sid), seq, used, switch_str_nil(caller));
		switch_api_execute("diameter", args, NULL, &stream);
		out = (char *)stream.data;
		{
			/* API prints every decoded header; DM-Result-Code covers Result-Code and Experimental-Result */
			char *rc = out ? strstr(out, "DM-Result-Code: ") : NULL;
			uqclass = (out && strstr(out, "+OK OK")) ? mm_ocs_classify(rc ? atoi(rc + 16) : 0) : MM_OCS_FAIL;
		}
		if (uqclass != MM_OCS_FAIL) {
			char *g = strstr(out, "AVP-Multiple-Services-Credit-Control_Granted-Service-Unit_CC-Time: ");
			if (uqclass == MM_OCS_DENY) deny = 1;        /* explicit OCS deny: never bypassed, even for MPS */
			if (g) granted = atoi(g + strlen("AVP-Multiple-Services-Credit-Control_Granted-Service-Unit_CC-Time: "));
			else if (uqclass == MM_OCS_NA) granted = 30; /* 4011: not charged, keep going */
		} else {
			int mps = !zstr(switch_channel_get_variable(channel, "mmtel_mps"));
			int exempt_cfg = switch_true(switch_channel_get_variable(channel, "mmtel_mps_bypass_charging_deny"));
			if (mps && exempt_cfg) {
				granted = 30;                      /* MPS priority: OCS unreachable does not cut the call */
				g_mps_charging_exempt++;
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
								  "MM_MPS charging-exempt reason=ocs-unreachable\n");
			} else if (zstr(policy) || strcasecmp(policy, "continue")) {
				deny = 1;                          /* OCS unreachable + terminate policy */
			} else {
				granted = 30;                      /* OCS unreachable + continue: keep going */
			}
		}
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
						  "MM_QUOTA seq=%d granted=%d deny=%d\n", seq, granted, deny);
		switch_safe_free(stream.data);
		if (deny || granted <= 0) {
			switch_channel_hangup(channel, SWITCH_CAUSE_ALLOTTED_TIMEOUT);
			mm_charging_stop(session);         /* CCR-T with final used units + cancel tick */
			switch_core_session_rwunlock(session);
			return;
		}
		switch_channel_set_variable_printf(channel, "mmtel_quota_expiry", "%ld", now + granted);
		mm_aoc_send(session, "aoc-d");              /* AoC-D: running cost each interval */
	}

	mm_quota_arm(uuid, 1);                          /* poll again in ~1s */
	switch_core_session_rwunlock(session);
}

/* ponytail: 1s supervision poll for CCR-Update timing (grant-window expiry). Cost is one
 * lightweight scheduler tick per call-second; a longer interval would suffice for OCS that
 * grant coarse windows. CCR-Terminate is event-driven, not part of this poll. */
static void mm_quota_arm(const char *uuid, int seconds)
{
	switch_scheduler_add_task(switch_epoch_time_now(NULL) + seconds, mm_quota_fire,
							  "mmtel_quota", MM_QUOTA_GROUP, 0, strdup(uuid), SSHF_FREE_ARG);
}

/* Cancel every pending quota task at module shutdown, before the .so unmaps. */
void mm_charging_shutdown(void)
{
	switch_scheduler_del_task_group(MM_QUOTA_GROUP);
}

/* Used-Service-Unit is reported per-interval (RFC 4006): the CC-Time consumed since the
 * last report, not cumulative since answer. mmtel_used_baseline holds the start of the
 * current reporting window (answer time initially, advanced after each CCR-Update). */
static long used_seconds(switch_channel_t *channel)
{
	const char *b = switch_channel_get_variable(channel, "mmtel_used_baseline");
	if (zstr(b)) b = switch_channel_get_variable(channel, "mmtel_answer_epoch");
	long base = zstr(b) ? 0 : atol(b);
	return base ? (long)switch_epoch_time_now(NULL) - base : 0;
}

/* CCR-T via the diameter API command; all values as avp: overrides so no channel/session is
 * needed (works from the hangup event after the session is destroyed). The pending quota tick
 * is not cancelled here — it self-terminates on its next fire (the guards in mm_quota_fire). */
static void send_ccr_terminate(const char *sid, const char *caller,
							   const char *seq_s, long used)
{
	switch_stream_handle_t stream = { 0 };
	char args[1024];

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

/* Immediate CCR-Update on the pinned Session-Id, driven by a mid-dialog party change
 * (e.g. SRVCC leg swap) rather than the quota grant-window timer. Shares the diameter API
 * shape with mm_quota_fire's inline CCR-U but is a distinct entry point: it does not touch
 * mmtel_quota_expiry, so it never perturbs the credit-window supervision. */
static void send_ccr_update(switch_channel_t *channel, const char *reason)
{
	switch_stream_handle_t stream = { 0 };
	char args[1024];
	const char *sid = switch_channel_get_variable(channel, "diameter_session_id");
	const char *caller = switch_channel_get_variable(channel, "mmtel_caller_e164");
	const char *seq_s = switch_channel_get_variable(channel, "mmtel_cc_seq");
	int seq = zstr(seq_s) ? 1 : atoi(seq_s);
	long used = used_seconds(channel);

	/* A CCR-Update is meaningless without a pinned Session-Id (RFC 6733/4006) — never emit an
	 * empty-session CCR-U. Reachable when a party-change (SRVCC/ECT) targets a leg with no
	 * charging context: e.g. the SRVCC race where the old access leg is destroyed before its
	 * Session-Id can be carried onto the STN-SR leg, or a leg whose CCR-I never established. */
	if (zstr(sid)) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		    "MM_CHARGING ccr-u skipped reason=%s no-session-id\n", switch_str_nil(reason));
		return;
	}

	switch_channel_set_variable_printf(channel, "mmtel_cc_seq", "%d", seq + 1);
	switch_channel_set_variable_printf(channel, "mmtel_used_baseline", "%ld",
	                                   (long)switch_epoch_time_now(NULL));
	SWITCH_STANDARD_STREAM(stream);
	switch_snprintf(args, sizeof(args),
		"request app=Ro command=CCR avp:diameter_session_id=%s avp:cc_request_type=2 "
		"avp:cc_request_number=%d avp:cc_requested_time=30 avp:cc_used_time=%ld avp:mmtel_caller_e164=%s",
		switch_str_nil(sid), seq, used, switch_str_nil(caller));
	switch_api_execute("diameter", args, NULL, &stream);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	                  "MM_CHARGING ccr-u reason=%s seq=%d used=%ld\n",
	                  switch_str_nil(reason), seq, used);
	switch_safe_free(stream.data);
}

void mm_charging_ccr_update(switch_core_session_t *session, const char *reason)
{
	send_ccr_update(switch_core_session_get_channel(session), reason);
}

/* AoC: render the OCS Cost-Information (RFC 4006, surfaced by mod_diameter as
 * diameter_avp_Cost-Information_*) into an advice-of-charge SIP INFO toward the caller.
 * The MM_AOC marker is the observable proof the AS consumed the Ro cost; wire delivery via
 * uuid_send_info is best-effort (this sandbox cannot observe in-dialog INFO on the wire). */
void mm_aoc_send(switch_core_session_t *session, const char *subtype)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *aoc = switch_channel_get_variable(channel, "mmtel_aoc");
	const char *digits = switch_channel_get_variable(channel, "diameter_avp_Cost-Information_Unit-Value_Value-Digits");
	const char *exp = switch_channel_get_variable(channel, "diameter_avp_Cost-Information_Unit-Value_Exponent");
	const char *cur = switch_channel_get_variable(channel, "diameter_avp_Cost-Information_Currency-Code");
	char body[256], args[512];
	switch_stream_handle_t stream = { 0 };

	if (zstr(aoc)) return;                                        /* AoC not provisioned */
	if (strcasecmp(aoc, "all") && !switch_stristr(subtype, aoc)) return;   /* subtype gated off */

	switch_snprintf(body, sizeof(body),
		"<aoc><type>%s</type><unit-cost digits=\"%s\" exponent=\"%s\" currency=\"%s\"/></aoc>",
		subtype, switch_str_nil(digits), switch_str_nil(exp), switch_str_nil(cur));
	SWITCH_STANDARD_STREAM(stream);
	switch_snprintf(args, sizeof(args), "%s application/vnd.etsi.aoc+xml %s",
					switch_core_session_get_uuid(session), body);
	switch_api_execute("uuid_send_info", args, NULL, &stream);
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					  "MM_AOC sub=%s digits=%s exp=%s cur=%s\n", subtype,
					  switch_str_nil(digits), switch_str_nil(exp), switch_str_nil(cur));
	switch_safe_free(stream.data);
}

/* Idempotent channel-context CCR-T: the MM_ROUTE_FAIL path (never-connected call) and the
 * quota-cutoff path call this while the session is still live. Sets mmtel_ccr_t_sent so the
 * later CHANNEL_HANGUP_COMPLETE event skips a duplicate. */
void mm_charging_stop(switch_core_session_t *session)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);

	if (switch_true(switch_channel_get_variable(channel, "mmtel_charging_started")) &&
		!switch_true(switch_channel_get_variable(channel, "mmtel_ccr_t_sent"))) {
		switch_channel_set_variable(channel, "mmtel_ccr_t_sent", "true");
		mm_aoc_send(session, "aoc-e");   /* AoC-E: final cost (inline teardown; best-effort on hangup event) */
		send_ccr_terminate(switch_channel_get_variable(channel, "diameter_session_id"),
						   switch_channel_get_variable(channel, "mmtel_caller_e164"),
						   switch_channel_get_variable(channel, "mmtel_cc_seq"),
						   used_seconds(channel));
	}
}

/* CHANNEL_HANGUP_COMPLETE handler — the reliable CCR-T trigger for a connected leg. The
 * signal bridge returns at through-connect and destroys the session within milliseconds of
 * hangup, so neither an inline call nor a poll can catch it; the event carries all needed
 * values as variable_* headers and needs no session. mmtel_ccr_t_sent (set by the inline
 * paths) suppresses a duplicate. */
void mm_charging_on_hangup(switch_event_t *event)
{
	const char *uuid = switch_event_get_header(event, "Unique-ID");
	const char *started = switch_event_get_header(event, "variable_mmtel_charging_started");
	const char *sent = switch_event_get_header(event, "variable_mmtel_ccr_t_sent");
	const char *base = switch_event_get_header(event, "variable_mmtel_used_baseline");
	long b, used;
	if (zstr(base)) base = switch_event_get_header(event, "variable_mmtel_answer_epoch");
	b = zstr(base) ? 0 : atol(base);
	used = b > 0 ? (long)switch_epoch_time_now(NULL) - b : 0;   /* final interval only, not cumulative */

	if (!uuid || !switch_true(started) || switch_true(sent)) return;
	send_ccr_terminate(switch_event_get_header(event, "variable_diameter_session_id"),
					   switch_event_get_header(event, "variable_mmtel_caller_e164"),
					   switch_event_get_header(event, "variable_mmtel_cc_seq"),
					   used < 0 ? 0 : used);
}


void mm_pcv_orig_value(mm_cfg_gen_t *gen, char *out, size_t len)
{
	char uuid[SWITCH_UUID_FORMATTED_LENGTH + 1];
	switch_uuid_str(uuid, sizeof(uuid));
	mm_pcv_format(uuid, gen->st.default_domain, out, len);
}

switch_status_t mm_charging_start(switch_core_session_t *session, mm_cfg_gen_t *gen)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *result, *code;
	mm_ocs_class_t ocs_class;

	if (switch_true(switch_channel_get_variable(channel, "mmtel_no_charge"))) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_CHARGING skipped: emergency un-charged\n");
		return SWITCH_STATUS_SUCCESS;   /* proceed with the call, no Ro lifecycle */
	}

	switch_channel_set_variable(channel, "cc_request_type", "1");
	switch_channel_set_variable(channel, "cc_request_number", "0");
	switch_channel_set_variable(channel, "mmtel_cc_seq", "1");
	switch_channel_set_variable(channel, "cc_requested_time", "30");
	switch_channel_set_variable(channel, "cc_used_time", NULL);
	switch_channel_set_variable(channel, "mmtel_on_ocs_failure", gen->st.on_ocs_failure);
	switch_channel_set_variable(channel, "mmtel_mps_bypass_charging_deny",
		gen->emerg.mps_bypass_charging_deny ? "true" : "false");
	switch_core_session_execute_application(session, "diameter_request", "app=Ro command=CCR");

	result = switch_channel_get_variable(channel, "diameter_result");
	code = switch_channel_get_variable(channel, "diameter_result_code");
	ocs_class = (!zstr(result) && !strcmp(result, "OK")) ? mm_ocs_classify(zstr(code) ? 0 : atoi(code)) : MM_OCS_FAIL;
	if (ocs_class == MM_OCS_FAIL) {
		int mps = !zstr(switch_channel_get_variable(channel, "mmtel_mps"));
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
						  "MM_CHARGING ccr-i failed (result=%s code=%s), policy=%s\n",
						  switch_str_nil(result), switch_str_nil(code), gen->st.on_ocs_failure);
		if (mps && gen->emerg.mps_bypass_charging_deny) {
			g_mps_charging_exempt++;
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
							  "MM_MPS charging-exempt reason=ccr-i-failed\n");
			return SWITCH_STATUS_SUCCESS;
		}
		return strcasecmp(gen->st.on_ocs_failure, "continue")
			   ? SWITCH_STATUS_FALSE : SWITCH_STATUS_SUCCESS;
	}
	if (ocs_class == MM_OCS_DENY) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_CHARGING deny %d at ccr-i\n", atoi(code));
		return SWITCH_STATUS_FALSE;
	}
	if (ocs_class == MM_OCS_NA) {   /* 4011: OCS says charging does not apply; continue uncharged */
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_CHARGING ccr-i not-applicable (4011), continuing uncharged\n");
		return SWITCH_STATUS_SUCCESS;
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
	{
		/* Arm the supervision tick: it polls for hangup (CCR-T) every ~1s and issues CCR-U
		 * when the granted credit window elapses. A zero grant means the OCS is not metering
		 * by time, so no update window — but the tick still runs to catch hangup for CCR-T. */
		const char *g = switch_channel_get_variable(channel,
			"diameter_avp_Multiple-Services-Credit-Control_Granted-Service-Unit_CC-Time");
		int granted = zstr(g) ? 0 : atoi(g);
		switch_channel_set_variable_printf(channel, "mmtel_quota_expiry", "%ld",
			granted > 0 ? (long)switch_epoch_time_now(NULL) + granted : 0L);
		mm_quota_arm(switch_core_session_get_uuid(session), 1);
	}
	return SWITCH_STATUS_SUCCESS;
}
