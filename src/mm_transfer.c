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

#include "mm_transfer.h"
#include "mm_config.h"
#include "mm_analysis.h"
#include "mm_profile.h"
#include "mm_services.h"
#include "mm_charging.h"
#include "mm_anchor.h"
#include "mm_imssf.h"

/* Empirical (S0b probe + Task 11 FS source inspection): sofia::transferor event headers for ECT.
 * Blind REFER (sofia.c:9526):
 *   variable_transfer_destination = "blind:<target>"
 *   variable_transfer_to          = "blind:<remote-uuid>"
 * Attended REFER with Replaces (sofia.c:9081-9086):
 *   variable_transfer_destination = NOT set (NULL) — only set for blind
 *   att_xfer_destination_peer_uuid = UUID of the consultation b_session (Replaces match)
 *   att_xfer_original_call_id     = br_a (transferee UUID)
 *   att_xfer_destination_call_id  = br_b (consultation peer's partner UUID)
 *   Target number: from consultation session caller profile (not in event headers)
 * Unique-ID = transferor's channel_a UUID (the one that received the REFER). */

/* Extract the bare E.164/user-part from variable_transfer_destination (blind REFER only).
 * Value arrives as "blind:+911140445005". Strip the prefix then @domain and ;params. */
static void transfer_dest_parse(const char *raw, char *out, size_t outlen)
{
	char buf[256];
	char *p;
	switch_snprintf(buf, sizeof(buf), "%s", raw ? raw : "");
	p = buf;
	if (!strncasecmp(p, "blind:", 6)) p += 6;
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
	else if (!strncasecmp(p, "satt:", 5)) p += 5;
	else if (!strncasecmp(p, "att:", 4)) p += 4;
	switch_snprintf(out, outlen, "%s", p);
	return *out ? out : NULL;
}

/* Bound to sofia::transferor (S0b). Handles both blind and attended ECT.
 *
 * Blind REFER: variable_transfer_destination="blind:<target>"; transferee UUID from
 *   variable_transfer_to or anchor table.
 * Attended REFER (Replaces): variable_transfer_destination is NOT set by FS.
 *   Detection: att_xfer_destination_peer_uuid is present in the event.
 *   Target number: from the consultation session's caller profile.
 *   remote_uuid: the consultation session UUID (att_xfer_destination_peer_uuid). */
void mm_transfer_on_refer(switch_event_t *event)
{
	const char *xferor_uuid = switch_event_get_header_nil(event, "Unique-ID");
	const char *dest_raw = switch_event_get_header_nil(event, "variable_transfer_destination");
	/* att_xfer_destination_peer_uuid: set by FS on the sofia::transferor event for attended REFER
	 * (sofia.c:9085); this is the UUID of the consultation b_session (Replaces match). */
	const char *consult_uuid_hdr = switch_event_get_header_nil(event, "att_xfer_destination_peer_uuid");
	char remote_uuid[64] = "";
	const char *served = switch_event_get_header_nil(event, "variable_mmtel_served_impu");
	const char *cs = switch_event_get_header_nil(event, "variable_mmtel_call_source");
	char target[MM_NUM];
	mm_cfg_gen_t *gen;
	mm_analysis_result_t tgt;
	switch_core_session_t *xs;
	int is_attended, anchored, i2;

	if (zstr(xferor_uuid)) return;
	anchored = switch_true(switch_event_get_header_nil(event, "variable_mmtel_anchor"));
	i2 = switch_true(switch_event_get_header_nil(event, "variable_mmtel_i2_origination"));
	if (!anchored && !i2) return;
	if (zstr(served)) return;

	/* Distinguish blind vs attended:
	 * - Blind: dest_raw starts with "blind:" (FS sofia.c:9526).
	 * - Attended: dest_raw is NULL; consult_uuid_hdr is present (FS sofia.c:9085). */
	is_attended = zstr(dest_raw) && !zstr(consult_uuid_hdr);
	if (!is_attended && zstr(dest_raw)) {
		/* Neither blind nor attended — skip. */
		return;
	}
	if (!is_attended && strncasecmp(dest_raw, "blind:", 6) != 0) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG,
		    "MM_ECT unknown dest prefix, skipping: %s\n", dest_raw);
		return;
	}

	if (is_attended) {
		/* Attended: get target number from the consultation session's caller profile.
		 * consult_uuid_hdr = b_session UUID (the dialog matched by Replaces). */
		switch_core_session_t *cs2 = switch_core_session_locate(consult_uuid_hdr);
		if (!cs2) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			    "MM_ECT reject reason=no-consult-session impu=%s uuid=%s\n",
			    switch_str_nil(served), consult_uuid_hdr);
			return;
		}
		{
			switch_channel_t *ch2 = switch_core_session_get_channel(cs2);
			switch_caller_profile_t *prof = switch_channel_get_caller_profile(ch2);
			if (!prof || zstr(prof->destination_number)) {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
				    "MM_ECT reject reason=no-consult-dest impu=%s\n", switch_str_nil(served));
				switch_core_session_rwunlock(cs2); return;
			}
			switch_snprintf(target, sizeof(target), "%s", prof->destination_number);
		}
		switch_snprintf(remote_uuid, sizeof(remote_uuid), "%s", consult_uuid_hdr);
		switch_core_session_rwunlock(cs2);
	} else {
		transfer_dest_parse(dest_raw, target, sizeof(target));
		if (zstr(target)) return;
	}

	if (!is_attended && !transfer_to_uuid(event, remote_uuid, sizeof(remote_uuid))) {
		/* Blind: fallback to anchor table if variable_transfer_to is absent. */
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
	if (!gen->analysis) { mm_config_release(gen); return; }   /* defensive: match mmtel_inbound's contract */

	/* Re-run number analysis on the target (E.164 + category). */
	mm_analysis_run(gen->analysis, target, 1, cs, NULL, &tgt);

	/* Rights + outgoing barring re-check via the transferor's live session (cache hit). */
	xs = switch_core_session_locate(xferor_uuid);
	if (!xs) { mm_config_release(gen); return; }
	{
		mmtel_session_profile_t p;
		switch_status_t ps = mm_profile_get(xs, gen, served, &p);
		/* FIX (Task 11): treat profile fetch failure OR unknown subscriber as reject.
		 * Previously p.found=false (cache miss / unknown sub) fell through with rights=1
		 * and no barring check — a false allow. Reject explicitly on either condition. */
		if (ps != SWITCH_STATUS_SUCCESS || !p.found) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			    "MM_ECT reject reason=no-profile impu=%s\n", switch_str_nil(served));
			switch_core_session_rwunlock(xs); mm_config_release(gen); return;
		}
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
	mm_imssf_fire(xs, gen, MM_IMSSF_DP_SS, "ect");

	if (!anchored) {
		/* I2: no anchor-table leg exists for this AS to move. FreeSWITCH's own native REFER
		 * handling (fire-transfer-events=true, no disable-transfer) already completes the
		 * transfer at the SIP-signaling level regardless of what this function does — the same
		 * race the anchored barred-reject case above already documents and accepts. This AS's
		 * job here is the rights/barring decision (already done) plus a charging party-change
		 * update, not media-plane execution.
		 * ponytail: charge via the still-locked xferor session (xs) rather than re-locating
		 * xferor_uuid after unlocking — FS's native REFER handling tears the transferor's leg
		 * down concurrently with this event handler, so a post-unlock re-locate races and can
		 * silently miss the session, dropping the CCR-U. */
		mm_charging_ccr_update(xs, is_attended ? "ect-attended-i2" : "ect-i2");
		switch_core_session_rwunlock(xs);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_ECT type=%s target=%s rights=1 i2=1\n", is_attended ? "attended" : "blind", tgt.number);
		mm_config_release(gen);
		return;
	}
	switch_core_session_rwunlock(xs);

	if (!is_attended) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_ECT type=blind target=%s rights=1\n", tgt.number);

		/* Blind: transfer the remote (transferee) leg to the new target via the scscf gateway.
		 * uuid_transfer on the remote leg keeps that leg (and its Ro session) and re-routes
		 * it to the new target, releasing the transferor from the bridge. Append RFC 4458
		 * History-Info (cause=302, indicating a transfer) on the target INVITE. */
		{
			switch_stream_handle_t s = { 0 };
			char args[512], pcv[192], hi_val[256];
			SWITCH_STANDARD_STREAM(s);
			switch_snprintf(hi_val, sizeof(hi_val),
			    "<sip:%s@%s;cause=302>;index=1.1", tgt.number, gen->st.default_domain);
			switch_snprintf(args, sizeof(args), "%s sip_h_History-Info %s", remote_uuid, hi_val);
			switch_api_execute("uuid_setvar", args, NULL, &s);
			switch_safe_free(s.data);

			/* mmtel retargets this leg itself (uuid_transfer re-INVITEs it directly, no CSCF
			 * hop in between), so it owns orig-ioi here. */
			mm_pcv_orig_value(gen, pcv, sizeof(pcv));
			SWITCH_STANDARD_STREAM(s);
			switch_snprintf(args, sizeof(args), "%s sip_h_P-Charging-Vector %s", remote_uuid, pcv);
			switch_api_execute("uuid_setvar", args, NULL, &s);
			switch_safe_free(s.data);

			SWITCH_STANDARD_STREAM(s);
			switch_snprintf(args, sizeof(args),
			    "%s 'sofia/gateway/%s/%s' XML default", remote_uuid, gen->st.scscf_gateway, tgt.number);
			switch_api_execute("uuid_transfer", args, NULL, &s);
			switch_safe_free(s.data);
		}

		/* Keep the pinned Ro session going (party-change CCR-U). The Session-Id lives on the
		 * anchored call's access leg (where mm_charging_start ran), NOT on remote_uuid
		 * (variable_transfer_to) — resolve it from the anchor table, same as the attended path. */
		{
			char acc[64] = "", rem2[64] = "";
			if (mm_anchor_lookup(served, acc, rem2, sizeof(acc)) == SWITCH_STATUS_SUCCESS && !zstr(acc)) {
				switch_core_session_t *as = switch_core_session_locate(acc);
				if (as) { mm_charging_ccr_update(as, "ect"); switch_core_session_rwunlock(as); }
			}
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
	} else {
		/* Attended (Replaces): remote_uuid = att_xfer_destination_peer_uuid from the event —
		 * the peer UUID of the held consultation leg (empirical: mod_sofia.so sets this var).
		 * xferor_uuid = the transferor (the leg that sent the REFER).
		 * FS auto-handles the three-way join when sofia::transferor fires for attended;
		 * we log the rights/barring decision and CCR-U for IMS charging. */
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_ECT type=attended target=%s rights=1\n", tgt.number);

		{
			/* Append History-Info on the consultation peer leg before FS bridges it. */
			switch_stream_handle_t s = { 0 };
			char args[512], pcv[192], hi_val[256];
			SWITCH_STANDARD_STREAM(s);
			switch_snprintf(hi_val, sizeof(hi_val),
			    "<sip:%s@%s;cause=302>;index=1.1", tgt.number, gen->st.default_domain);
			switch_snprintf(args, sizeof(args), "%s sip_h_History-Info %s", remote_uuid, hi_val);
			switch_api_execute("uuid_setvar", args, NULL, &s);
			switch_safe_free(s.data);

			mm_pcv_orig_value(gen, pcv, sizeof(pcv));
			SWITCH_STANDARD_STREAM(s);
			switch_snprintf(args, sizeof(args), "%s sip_h_P-Charging-Vector %s", remote_uuid, pcv);
			switch_api_execute("uuid_setvar", args, NULL, &s);
			switch_safe_free(s.data);

			/* uuid_bridge joins the transferor's far-end to the consultation peer.
			 * ponytail: uuid_bridge requires both legs parked/held. If FS already
			 * bridged them (fire-transfer-events without disable-transfer), this is
			 * a no-op / -ERR — same enforcement limitation as blind. */
			SWITCH_STANDARD_STREAM(s);
			switch_snprintf(args, sizeof(args), "%s %s", xferor_uuid, remote_uuid);
			switch_api_execute("uuid_bridge", args, NULL, &s);
			switch_safe_free(s.data);
		}

		/* CCR-U on the anchored call's charging leg (party-change). The consultation peer
		 * (remote_uuid) is a separate dialog with no pinned Ro session; the original charging
		 * context (diameter_session_id) lives on the anchored call's access leg where
		 * mm_charging_start ran — resolve it from the anchor table (cf. Task 8 SRVCC). */
		{
			char acc[64] = "", rem[64] = "";
			if (mm_anchor_lookup(served, acc, rem, sizeof(acc)) == SWITCH_STATUS_SUCCESS && !zstr(acc)) {
				switch_core_session_t *as = switch_core_session_locate(acc);
				if (as) { mm_charging_ccr_update(as, "ect-attended"); switch_core_session_rwunlock(as); }
			}
		}

		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_ECT type=attended joined=1\n");
	}

	mm_config_release(gen);
}
