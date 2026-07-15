#include "mm_transfer.h"
#include "mm_config.h"
#include "mm_analysis.h"
#include "mm_profile.h"
#include "mm_services.h"
#include "mm_charging.h"
#include "mm_anchor.h"

/* Empirical (S0b probe): sofia::transferor event header names for ECT.
 * Refer-To target is NOT in "Refer-To"/"variable_sip_refer_to" (those are null).
 * Actual source:
 *   variable_transfer_destination = "blind:<target>" (strip "blind:" prefix)
 *   variable_transfer_to          = "blind:<remote-uuid>" (the leg being transferred)
 *   Unique-ID                     = transferor's own UUID (not "Transferor-UUID")
 * The "blind:" prefix is set by switch_ivr.c for blind REFER; attended REFER uses "att:" prefix. */

/* Extract the bare E.164/user-part from variable_transfer_destination.
 * Value arrives as "blind:+911140445005" or "blind:0016502530000@ims.test".
 * Strip the prefix, then strip any @domain and ;params. */
static void transfer_dest_parse(const char *raw, char *out, size_t outlen)
{
	char buf[256];
	char *p;
	switch_snprintf(buf, sizeof(buf), "%s", raw ? raw : "");
	p = buf;
	/* strip "blind:" or "att:" prefix */
	if (!strncasecmp(p, "blind:", 6)) p += 6;
	else if (!strncasecmp(p, "att:", 4)) p += 4;
	/* strip sip:/ sips: URI scheme if present */
	if (!strncasecmp(p, "sip:", 4)) p += 4;
	else if (!strncasecmp(p, "sips:", 5)) p += 5;
	/* strip @domain */
	{ char *at = strchr(p, '@'); if (at) *at = '\0'; }
	/* strip ;params */
	{ char *sc = strchr(p, ';'); if (sc) *sc = '\0'; }
	switch_snprintf(out, outlen, "%s", p);
}

/* Extract the UUID from variable_transfer_to which arrives as "blind:<uuid>". */
static const char *transfer_to_uuid(switch_event_t *event, char *out, size_t outlen)
{
	const char *v = switch_event_get_header_nil(event, "variable_transfer_to");
	const char *p = v;
	if (zstr(p)) return NULL;
	if (!strncasecmp(p, "blind:", 6)) p += 6;
	else if (!strncasecmp(p, "att:", 4)) p += 4;
	switch_snprintf(out, outlen, "%s", p);
	return *out ? out : NULL;
}

/* Bound to sofia::transferor (S0b). Reads the transferor UUID + Refer-To from the event and,
 * for anchored calls only, re-applies rights + outgoing barring before driving a blind transfer
 * of the far (transferee) party to the new target, keeping the pinned charging session. */
void mm_transfer_on_refer(switch_event_t *event)
{
	/* Transferor UUID: the channel that received the REFER (its Unique-ID on the event). */
	const char *xferor_uuid = switch_event_get_header_nil(event, "Unique-ID");
	/* Target: parsed from variable_transfer_destination ("blind:<target>"). */
	const char *dest_raw = switch_event_get_header_nil(event, "variable_transfer_destination");
	/* Transferee UUID: the remote bridged leg being handed off ("blind:<uuid>"). */
	char remote_uuid[64] = "";
	/* Served IMPU and call-source for profile fetch and number analysis. */
	const char *served = switch_event_get_header_nil(event, "variable_mmtel_served_impu");
	const char *cs = switch_event_get_header_nil(event, "variable_mmtel_call_source");
	char target[MM_NUM];
	mm_cfg_gen_t *gen;
	mm_analysis_result_t tgt;
	switch_core_session_t *xs;

	if (zstr(xferor_uuid)) return;
	/* Only act on anchored calls — the anchor var is set by mmtel_inbound on anchor-eligible legs. */
	if (!switch_true(switch_event_get_header_nil(event, "variable_mmtel_anchor"))) return;
	if (zstr(served)) return;
	/* Only blind REFER (variable_transfer_destination starts with "blind:"). Attended handled in Task 11. */
	if (zstr(dest_raw) || strncasecmp(dest_raw, "blind:", 6)) return;

	transfer_dest_parse(dest_raw, target, sizeof(target));
	if (zstr(target)) return;

	if (!transfer_to_uuid(event, remote_uuid, sizeof(remote_uuid))) {
		/* Fallback: look up the remote UUID from the anchor table. */
		char acc[64] = "";
		if (!(gen = mm_config_acquire())) return;
		if (mm_anchor_lookup(served, acc, remote_uuid, sizeof(remote_uuid)) != SWITCH_STATUS_SUCCESS || zstr(remote_uuid)) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			    "MM_ECT reject reason=no-anchor impu=%s\n", switch_str_nil(served));
			mm_config_release(gen); return;
		}
		mm_config_release(gen);
	}

	if (!(gen = mm_config_acquire())) return;

	/* Re-run number analysis on the target (E.164 + category). */
	mm_analysis_run(gen->analysis, target, 1, cs, NULL, &tgt);

	/* Rights + outgoing barring re-check via the transferor's live session (cache hit). */
	xs = switch_core_session_locate(xferor_uuid);
	if (!xs) { mm_config_release(gen); return; }
	{
		mmtel_session_profile_t p;
		if (mm_profile_get(xs, gen, served, &p) == SWITCH_STATUS_SUCCESS && p.found) {
			if (!p.ect_allowed) {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
				    "MM_ECT reject reason=no-rights impu=%s\n", switch_str_nil(served));
				switch_core_session_rwunlock(xs); mm_config_release(gen); return;
			}
			if (mm_services_check_barring(&p, 0, tgt.number, tgt.category, 0) != MM_SVC_ALLOW) {
				/* LIMITATION: returning without uuid_transfer expresses the AS barring
				 * decision but does NOT prevent the transfer — with fire-transfer-events
				 * FS auto-executes the REFER concurrently (the double-transfer race), and
				 * disable-transfer=true silences the event so the AS can't own it in this
				 * FS version. Media-plane enforcement is deferred to the S-CSCF re-applying
				 * barring on the transfer INVITE (see task-10-report.md / spec 4.4, 7). */
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
				    "MM_ECT reject reason=barred target=%s\n", tgt.number);
				switch_core_session_rwunlock(xs); mm_config_release(gen); return;
			}
		}
	}
	switch_core_session_rwunlock(xs);

	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_ECT type=blind target=%s rights=1\n", tgt.number);

	/* Blind: transfer the remote (transferee) leg to the new target via the scscf gateway.
	 * uuid_transfer on the remote leg keeps that leg (and its Ro session) and re-routes
	 * it to the new target, releasing the transferor from the bridge. Append RFC 4458
	 * History-Info (cause=302, indicating a transfer) on the target INVITE. */
	{
		switch_stream_handle_t s = { 0 };
		char args[512];
		SWITCH_STANDARD_STREAM(s);
		switch_snprintf(args, sizeof(args),
		    "%s sip_h_History-Info=<sip:%s@%s;cause=302>;index=1.1",
		    remote_uuid, tgt.number, gen->st.default_domain);
		switch_api_execute("uuid_setvar", args, NULL, &s);
		switch_safe_free(s.data);

		SWITCH_STANDARD_STREAM(s);
		switch_snprintf(args, sizeof(args),
		    "%s 'sofia/gateway/%s/%s' XML default", remote_uuid, gen->st.scscf_gateway, tgt.number);
		switch_api_execute("uuid_transfer", args, NULL, &s);
		switch_safe_free(s.data);
	}

	/* Keep the pinned Ro session going (party-change CCR-U). */
	{
		switch_core_session_t *rs = switch_core_session_locate(remote_uuid);
		if (rs) { mm_charging_ccr_update(rs, "ect"); switch_core_session_rwunlock(rs); }
	}

	/* Release the transferor's access leg (it dropped out of the call on the REFER). */
	{
		switch_stream_handle_t s = { 0 };
		SWITCH_STANDARD_STREAM(s);
		switch_api_execute("uuid_kill", xferor_uuid, NULL, &s);
		switch_safe_free(s.data);
	}

	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_ECT bridged transferor_released=1\n");
	mm_config_release(gen);
}
