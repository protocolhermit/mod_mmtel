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

#include "mm_services.h"
#include "mm_charging.h"
#include "mm_anchor.h"
#include "mm_media.h"
#include "mm_reg.h"
#include "mm_li.h"
#include "mm_imssf.h"
#include "mm_ics.h"
#include "mm_ccbs.h"
#include "mm_identity.h"
#include "mm_hook_plan.h"

int mm_services_caller_anonymous(switch_channel_t *channel)
{
	const char *privacy = switch_channel_get_variable(channel, "sip_Privacy");
	if (zstr(privacy)) privacy = switch_channel_get_variable(channel, "sip_h_Privacy");
	const char *from = switch_channel_get_variable(channel, "sip_from_uri");
	const char *cid = switch_channel_get_variable(channel, "caller_id_number");
	const char *pai = switch_channel_get_variable(channel, "mmtel_pai");

	/* RFC 3323 Privacy tokens indicating the caller wants identity withheld */
	if (!zstr(privacy)) {
		char pbuf[256];
		char *tok, *save = NULL;
		switch_snprintf(pbuf, sizeof(pbuf), "%s", privacy);
		for (tok = strtok_r(pbuf, "; \t", &save); tok; tok = strtok_r(NULL, "; \t", &save)) {
			if (!strcasecmp(tok, "id") || !strcasecmp(tok, "header") || !strcasecmp(tok, "user")) return 1;
		}
	}
	if (!zstr(from) && switch_stristr("anonymous", from)) return 1;
	if (!zstr(cid) && switch_stristr("anonymous", cid)) return 1;
	if (!zstr(pai) && switch_stristr("anonymous", pai)) return 1;
	return 0;
}

int mm_services_bar_rule_hits(mm_bar_rule_t *r, const char *peer_e164, const char *peer_category,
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
		if (mm_services_bar_rule_hits(&rules[i], peer_e164, peer_category, caller_anonymous)) {
			return (term && rules[i].anonymous) ? MM_SVC_REJECT_433 : MM_SVC_REJECT_603;
		}
	}
	return MM_SVC_ALLOW;
}

void mm_services_apply_oir(switch_channel_t *channel, mmtel_session_profile_t *p)
{
	if (p->oir_active) switch_channel_set_variable(channel, "mmtel_oir", "1");
}

static int cause_is_busy(switch_call_cause_t c)
{
	return c == SWITCH_CAUSE_USER_BUSY;
}

static int cause_is_noanswer(switch_call_cause_t c)
{
	return c == SWITCH_CAUSE_NO_ANSWER || c == SWITCH_CAUSE_NO_USER_RESPONSE ||
		   c == SWITCH_CAUSE_ALLOTTED_TIMEOUT || c == SWITCH_CAUSE_PROGRESS_TIMEOUT ||
		   c == SWITCH_CAUSE_ORIGINATOR_CANCEL;
}

/* re-analyze the diversion target and append an RFC 4458 History-Info entry */
static void mm_divert(switch_core_session_t *session, mm_cfg_gen_t *gen,
					  mmtel_session_profile_t *p, const char *target, int hi_cause,
					  mm_analysis_result_t *cur, char *history, size_t hlen, int *diversions)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *pani = switch_channel_get_variable(channel, "mmtel_pani");
	char entry[MM_TGT + 64];

	if (zstr(pani)) pani = switch_channel_get_variable(channel, "sip_h_P-Access-Network-Info");
	(*diversions)++;
	switch_snprintf(entry, sizeof(entry), "%s<sip:%s@%s;cause=%d>;index=1.%d",
					history[0] ? ", " : "", cur->number,
					gen->st.default_domain, hi_cause, *diversions);
	strncat(history, entry, hlen - strlen(history) - 1);
	mm_analysis_run(gen->analysis, target, 1, p->call_source, pani, cur);
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					  "MM_DIVERT cause=%d -> %s (diversion %d)\n", hi_cause, cur->number, *diversions);
	mm_li_iri_ch(session, gen, "supp-service:cdiv");
	mm_imssf_fire(session, gen, MM_IMSSF_DP_SS, "cdiv");
}

switch_status_t mm_services_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								  mmtel_session_profile_t *p, mm_analysis_result_t *callee,
								  int term)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	mm_analysis_result_t cur = *callee;
	char history[1024] = "";
	int diversions = 0;

	{
		int anchored = switch_true(switch_channel_get_variable(channel, "mmtel_anchor"));
		if (anchored) {
			/* Full-media anchor: FS owns signaling on both legs (S0b). The leg stays in an active
			 * audio_bridge (CS_EXCHANGE_MEDIA), NOT the hibernating signal_bridge of bypass/proxy. */
			switch_channel_set_variable(channel, "bypass_media", "false");
			switch_channel_set_variable(channel, "proxy_media", "false");
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			                  "MM_ANCHOR mode=full impu=%s\n",
			                  switch_str_nil(switch_channel_get_variable(channel, "mmtel_served_impu")));
		} else {
			switch_channel_set_variable(channel, "bypass_media", "true");
		}
	}
	switch_channel_set_variable(channel, "hangup_after_bridge", "true");

	/* Reserve credit once, before ringing any callee, while the caller is still
	 * unanswered. On OCS denial (4012) the caller is released with 603 Decline and
	 * no callee is rung. On grant the session-based originate below auto-answers the
	 * caller on callee answer, preserving end-to-end bypass media. CCR-Terminate is
	 * sent inline once the bridge returns (mm_charging_stop). */
	if (mm_charging_start(session, gen) != SWITCH_STATUS_SUCCESS) {
		switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);   /* unanswered -> 603 */
		return SWITCH_STATUS_FALSE;
	}

	mm_media_arm_ringback(session, gen);   /* RBT/PRBT: native early media on the anchored A-leg */

	if (term && p->cfu_active) {
		mm_divert(session, gen, p, p->cfu_target, 302, &cur, history, sizeof(history), &diversions);
	}

	/* T-ADS (ICS, TS 23.292 §6.4): when a cs-gateway is provisioned, mm_ics_tads_apply decides
	 * PS vs CS and, on CS, sets mmtel_tads_gateway for the endpoint-selection block below — a
	 * live CS call beats CFNRc's voicemail diversion. Always runs (even domain=ps) so the
	 * MM_TADS marker/counters cover every terminating call. */
	if (term) {
		mm_reg_state_t reach = mm_reg_reachability(switch_channel_get_variable(channel, "mmtel_served_impu"));
		mm_ics_tads_apply(session, gen, switch_channel_get_variable(channel, "mmtel_served_impu"), reach);

		/* CFNRc (TS 24.604 not-reachable): unchanged pre-ICS behavior when no cs-gateway is
		 * configured. UNKNOWN (no record / redis down) is NOT unreachable — those calls route
		 * normally (non-regression). */
		if (reach == MM_REG_UNREACHABLE && zstr(gen->st.cs_gateway)) {
			if (p->cfnrc_active) {
				mm_divert(session, gen, p, p->cfnrc_target, 404, &cur, history, sizeof(history), &diversions);
			} else {
				mm_media_announce(session, gen, "unavailable");   /* SP4 clip if configured */
				mm_charging_stop(session);
				switch_channel_hangup(channel, SWITCH_CAUSE_NO_USER_RESPONSE);   /* 480 */
				return SWITCH_STATUS_FALSE;
			}
		}
	}

	for (;;) {
		switch_core_session_t *peer = NULL;
		switch_call_cause_t cause = SWITCH_CAUSE_NONE;
		char dialstr[4096];  /* Task 7: bumped from 2048; Identity header (~500 B) + rp_frag + History-Info */
		char target[MM_TGT + 16];
		const char *oir = switch_channel_get_variable(channel, "mmtel_oir");
		const char *caller_num = switch_channel_get_variable(channel, "mmtel_caller_e164");
		int anchored = switch_true(switch_channel_get_variable(channel, "mmtel_anchor"));
		int callee_busy = term && switch_true(switch_channel_get_variable(channel, "mmtel_callee_busy"));
		int cw = term && p->cw_active && callee_busy;   /* TS 24.615: waiting only when genuinely busy */
		int timeout = (term && p->cfnr_active && p->cfnr_timer > 0)
					  ? p->cfnr_timer : gen->st.no_reply_timer;
		int tir = anchored && p->tir_active;
		int tip_withhold = anchored && !p->tip_subscribed;

		if (tir)
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			                  "MM_TIR active=1 privacy=id\n");
		if (tip_withhold || tir)
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			                  "MM_TIP subscribed=%d withheld=1\n", p->tip_subscribed);
		else if (anchored && p->tip_subscribed)
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			                  "MM_TIP subscribed=1\n");
		if (tir || tip_withhold) {
			/* TS 24.608 / RFC 3325: assert the real connected identity and mark it Privacy: id;
			 * the trust-domain boundary strips it. sofia has no privacy flag for responses (its
			 * own connected-identity header is always privacy=off), so suppress that and add
			 * both headers ourselves. After a CDIV the connected party is the diverted-to
			 * target (TS 24.604 / 24.608), not the served user. ponytail: asserts the target
			 * the AS routed to; a downstream re-divert would differ -- read the answering
			 * leg's PAI then. */
			const char *served = switch_channel_get_variable(channel, "mmtel_served_impu");
			switch_channel_set_variable(channel, "sip_cid_in_1xx", "false");
			switch_channel_set_variable(channel, "sip_rh_Privacy", "id");
			if (diversions > 0)
				switch_channel_set_variable_printf(channel, "sip_rh_P-Asserted-Identity", "<sip:%s@%s>",
				                                   cur.number, gen->st.default_domain);
			else if (!zstr(served))
				switch_channel_set_variable_printf(channel, "sip_rh_P-Asserted-Identity", "<%s>", served);
		}

		if (term && p->cw_active && diversions == 0) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			                  "MM_CW active=1 busy=%d%s\n", callee_busy,
			                  cw ? " alert_info_armed=call-waiting" : "");
			mm_li_iri_ch(session, gen, "supp-service:cw");
			mm_imssf_fire(session, gen, MM_IMSSF_DP_SS, "cw");
		}

		if (term && diversions == 0 && callee_busy && !p->cw_active) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			                  "MM_CW busy=1 no_cw reject=486\n");
			mm_charging_stop(session);
			switch_channel_hangup(channel, SWITCH_CAUSE_USER_BUSY);   /* 486 */
			return SWITCH_STATUS_FALSE;
		}

		if (term && p->mcid_active && diversions == 0) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
							  "MM_MCID active=1 caller=%s\n", zstr(caller_num) ? "anonymous" : caller_num);
			mm_li_iri_ch(session, gen, "supp-service:mcid");
		}

		/* spec 4.1: npdi preserved on egress so downstream skips re-dipping;
		 * the target is already the LRN when rn was present */
		{
			const char *enum_uri = switch_channel_get_variable(channel, "mmtel_enum_target");
			const char *orig_ruri = switch_channel_get_variable(channel, "mmtel_orig_ruri");
			if (!zstr(enum_uri)) {
				const char *addr = enum_uri;
				/* gateway dial-string wants the bare addr-spec; strip whichever scheme uri_safe admitted */
				if (!strncasecmp(addr, "sips:", 5)) addr += 5;
				else if (!strncasecmp(addr, "sip:", 4)) addr += 4;
				else if (!strncasecmp(addr, "tel:", 4)) addr += 4;
				switch_snprintf(target, sizeof(target), "%s", addr);
			} else if (!zstr(orig_ruri)) {
				switch_snprintf(target, sizeof(target), "%s", orig_ruri);
			} else {
				switch_snprintf(target, sizeof(target), "%s%s", cur.number,
					switch_true(switch_channel_get_variable(channel, "mmtel_npdi")) ? ";npdi=yes" : "");
			}
		}

		/* External policy FORWARD outranks both the ENUM/LNP-resolved target and
		 * the subscriber's own CDIV rules: the operator configured the hook, the
		 * subscriber did not. Scheme is stripped for the same reason as the ENUM
		 * branch above -- the gateway dial-string wants a bare addr-spec. */
		const char *hook_fwd = switch_channel_get_variable(channel, "mmtel_hook_forward");
		/* Re-validated here, not just at FORWARD's own validate_one(): SET_VARIABLE
		 * can also set mmtel_hook_forward (it's in the mmtel_hook_* carve-out,
		 * mm_hook_var_key_ok()), with only a CRLF check on the value -- no
		 * dial-string-metacharacter check. Since this is the one place every path
		 * to a forward override converges, re-checking here closes that reopened
		 * gap regardless of which action type set the variable (same pattern as
		 * mm_hook_media_tap_attach()'s re-validation of the tap token). */
		if (!zstr(hook_fwd) && !mm_hook_forward_target_ok(hook_fwd)) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			                  "MM_HOOK forward target failed re-validation, ignored: %s\n", hook_fwd);
			hook_fwd = NULL;
		}
		if (!zstr(hook_fwd)) {
			const char *addr = hook_fwd;
			if (!strncasecmp(addr, "sips:", 5)) addr += 5;
			else if (!strncasecmp(addr, "sip:", 4)) addr += 4;
			else if (!strncasecmp(addr, "tel:", 4)) addr += 4;
			switch_snprintf(target, sizeof(target), "%s", addr);
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO,
			                  "MM_HOOK route target overridden by hook: %s\n", hook_fwd);
		}

		/* Multi-device parallel fork: on the primary (undiverted) terminating attempt, race
		 * switch_ivr_originate against several endpoints — first to answer wins, FS CANCELs the
		 * rest. FA (flexible-alerting group targets) takes precedence and REPLACES the served
		 * user's own registered-contacts fork when active — it is provisioned as its own hunt
		 * group, not layered onto personal multi-device ringing. The CANCEL losers carry
		 * Reason: SIP;cause=200;text="Call completed elsewhere" natively via FreeSWITCH's
		 * LOSE_RACE path in mod_sofia (confirmed by S-FORK spike) — no channel variable needed. */
		/* ponytail: 3072 bytes = safe for 8 contacts × ~256 chars each + gateway prefix overhead */
		char endpoints[3072];
		int forked = 0;
		if (term && diversions == 0 && p->fa_active && p->fa_count > 0) {
			char fa_dup[MM_FA_TGT_MAX]; char *tok, *save = NULL; size_t u = 0; int i = 0;
			switch_copy_string(fa_dup, p->fa_targets, sizeof(fa_dup));
			endpoints[0] = '\0';
			for (tok = strtok_r(fa_dup, ",", &save); tok && i < p->fa_count; tok = strtok_r(NULL, ",", &save), i++) {
				const char *addr = tok;
				if (!strncasecmp(addr, "sips:", 5)) addr += 5;
				else if (!strncasecmp(addr, "sip:", 4)) addr += 4;
				else if (!strncasecmp(addr, "tel:", 4)) addr += 4;
				if (u >= sizeof(endpoints)) break;
				u += (size_t)switch_snprintf(endpoints + u, sizeof(endpoints) - u,
											 "%ssofia/gateway/%s/%s",
											 i ? "," : "", gen->st.scscf_gateway, addr);
			}
			forked = 1;
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
							  "MM_FA targets=%d\n", p->fa_count);
		} else if (term && diversions == 0 && zstr(hook_fwd)) {
			const char *served = switch_channel_get_variable(channel, "mmtel_served_impu");
			if (!zstr(served)) {
				mm_reg_contact_t ct[MM_REG_MAX_CONTACTS];
				int nct = mm_reg_lookup(served, ct, MM_REG_MAX_CONTACTS), i;
				if (nct > 0) {
					size_t u = 0; endpoints[0] = '\0';
					for (i = 0; i < nct; i++) {
						const char *ruri = !zstr(ct[i].gruu) ? ct[i].gruu : ct[i].contact;
						if (u >= sizeof(endpoints)) break;   /* defensive: buffer full (unreachable at 8 contacts) */
						u += (size_t)switch_snprintf(endpoints + u, sizeof(endpoints) - u,
						                             "%ssofia/gateway/%s/%s",
						                             i ? "," : "", gen->st.scscf_gateway, ruri);
					}
					forked = 1;
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					                  "MM_FORK targets=%d\n", nct);
				}
			}
		}
		/* A live-registered served user forks to its own devices; the ENUM/LNP-resolved `target`
		 * computed above applies only to this non-forked single-target route. */
		if (!forked) {
				const char *tads_gw = switch_channel_get_variable(channel, "mmtel_tads_gateway");
				const char *rr = switch_channel_get_variable(channel, "mmtel_roam_route");
				if (!zstr(tads_gw)) {
					/* T-ADS CS breakout: dial the raw E.164 via the CS gateway, ignoring any
					 * ENUM/LNP-resolved SIP URI or NPDI suffix in `target` — both are PS-domain
					 * routing concepts that don't apply to a CS-gateway target. */
					switch_snprintf(endpoints, sizeof(endpoints), "sofia/gateway/%s/%s", tads_gw, cur.number);
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					                  "MM_TADS egress gateway=%s target=%s\n", tads_gw, cur.number);
				} else if (!zstr(rr)) {
					/* SP9 LBO/TRF: route via the visited-network breakout instead of the home
					 * scscf gateway so media does not trombone back to the HPLMN. */
					switch_snprintf(endpoints, sizeof(endpoints), "%s%s", rr, target);
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					                  "MM_ROAM egress route=%s target=%s\n", rr, target);
				} else {
					switch_snprintf(endpoints, sizeof(endpoints), "sofia/gateway/%s/%s",
					                gen->st.scscf_gateway, target);
				}
			}

		{
			/* SP7 security: pass through only the classifier's sanitized Resource-Priority
			 * (mmtel_mps = "<whitelisted-ns>.<int-priority>"), NEVER the raw inbound header.
			 * A raw header value is caller-influenceable and could carry dial-string
			 * metacharacters (e.g. '}') that break out of the {var} block to inject an extra
			 * originate leg. mmtel_mps is safe by construction: its namespace exact-matches the
			 * config whitelist and its priority is an integer (mm_emerg_classify). This also
			 * bounds the passthrough to classified MPS calls (mmtel.md §12.2 trust boundary). */
			const char *rp = switch_channel_get_variable(channel, "mmtel_mps");
			char rp_frag[64] = "";
			if (!zstr(rp)) {
				switch_snprintf(rp_frag, sizeof(rp_frag), ",sip_h_Resource-Priority=%s", rp);
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
								  "MM_MPS egress rp=%s\n", rp);
			}
			/* STI-AS: the classifier-signed Identity header (safe: 3 base64url segments + fixed
			 * params, no dial-string metacharacters). Pre-armed on the originate like OIR privacy.
			 * sofia_glue_do_invite emits sip_h_identity twice -- once as SIPTAG_IDENTITY_STR and
			 * again via the generic sip_h_* extra-header loop -- so drop it from the loop. */
			const char *idh = switch_channel_get_variable(channel, "mmtel_identity");
			char id_frag[2160] = "";
			if (!zstr(idh))
				switch_snprintf(id_frag, sizeof(id_frag),
				                ",exclude_outgoing_extra_header=^sip_h_[Ii]dentity$,sip_h_Identity=%s", idh);
			/* Only an actual diversion/forward (mm_divert already ran, or an operator hook
			 * forward is in play) makes mmtel the origination point for this leg -- a plain
			 * terminating attempt (diversions==0, no hook_fwd) still routes back out through
			 * the scscf_gateway to the same S-CSCF that sent the INVITE in, which owns PCV for
			 * that hop, not mmtel; nothing is stamped there. */
			char pcv_val[192], pcv_frag[220] = "";
			if (diversions > 0 || !zstr(hook_fwd)) {
				mm_pcv_orig_value(gen, pcv_val, sizeof(pcv_val));
				switch_snprintf(pcv_frag, sizeof(pcv_frag), ",sip_h_P-Charging-Vector='%s'", pcv_val);
			}
			/* format: 11 × %s = 11 args (anchored, caller_num, oir, cw, hi-open, hi-val, hi-close, rp_frag, id_frag, pcv_frag, endpoints) */
			switch_snprintf(dialstr, sizeof(dialstr),
				"{%signore_early_media=false,origination_caller_id_number=%s%s%s%s%s%s%s%s%s}%s",
				anchored ? "proxy_media=false," : "",
				zstr(caller_num) ? "anonymous" : caller_num,
				/* OIR (TS 24.607 / RFC 3323): sofia's privacy flags keep the real identity in PAI
				 * and mark it Privacy: id (pid trunks) or RPID privacy=full (rpid trunks); the From
				 * is anonymised separately so PAI isn't. sip_h_Privacy covers rpid trunks, where
				 * sofia emits no Privacy header -- on pid trunks sofia's own header replaces it.
				 * origination_privacy replaces the whole flag set, so "screen" must be restated or
				 * sofia demotes the identity to P-Preferred-Identity (sofia_glue.c CID_TYPE_PID). */
				!zstr(oir) ? ",origination_privacy=screen:hide_name:hide_number,sip_h_Privacy=id"
				             ",sip_from_display=Anonymous,sip_from_uri=sip:anonymous@anonymous.invalid" : "",
				cw ? ",sip_h_Alert-Info='<urn:alert:service:call-waiting>'" : "",
				history[0] ? ",sip_h_History-Info='" : "",
				history[0] ? history : "",
				history[0] ? "'" : "",
				rp_frag,
				id_frag,
				pcv_frag,
				endpoints);
		}
		{
			const char *log_tgt = switch_channel_get_variable(channel, "mmtel_enum_target");
			if (zstr(log_tgt)) log_tgt = switch_channel_get_variable(channel, "mmtel_orig_ruri");
			/* log what is actually dialed: the fork list when forked, else the ENUM/orig-splice target, else the number */
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
							  "MM_ROUTE target=%s category=%s diversions=%d\n",
							  forked ? endpoints : (!zstr(log_tgt) ? log_tgt : cur.number),
							  cur.category, diversions);
		}

		if (switch_ivr_originate(session, &peer, &cause, dialstr, (uint32_t)timeout,
								 NULL, NULL, NULL, NULL, NULL, SOF_NONE, NULL, NULL) == SWITCH_STATUS_SUCCESS && peer) {
			{
				long ans = (long)switch_epoch_time_now(NULL);
				switch_channel_set_variable_printf(channel, "mmtel_answer_epoch", "%ld", ans);
				switch_channel_set_variable_printf(channel, "mmtel_used_baseline", "%ld", ans);
			}
			if (anchored)   /* register the anchored call so a later STN-SR can find both legs */
				mm_anchor_register(switch_channel_get_variable(channel, "mmtel_served_impu"),
								   switch_core_session_get_uuid(session),
								   switch_core_session_get_uuid(peer),
								   gen->st.node_id, 0 /*provisional*/,
								   switch_true(switch_channel_get_variable(channel, "mmtel_emerg_anchor")));
			mm_aoc_send(session, "aoc-s");   /* AoC-S: tariff at answer */
			switch_ivr_multi_threaded_bridge(session, peer, NULL, NULL, NULL);
			switch_core_session_rwunlock(peer);
			/* A bypass-media signal bridge returns at through-connect, not at hangup, and the
			 * session is destroyed within ms of hangup — so CCR-Terminate is driven by the
			 * CHANNEL_HANGUP_COMPLETE event handler (mm_charging_on_hangup), which reads the
			 * needed values from the event headers after the session is gone. */
			return SWITCH_STATUS_SUCCESS;
		}

		if (cw && cause_is_busy(cause) && p->cfb_active)
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
							  "MM_CW active=1 cfb_suppressed=1\n");   /* CW takes precedence over CFB */

		if (term && diversions < gen->st.max_diversions) {
			if (cause_is_busy(cause) && p->cfb_active && !cw) {
				mm_divert(session, gen, p, p->cfb_target, 486, &cur, history, sizeof(history), &diversions);
				continue;
			}
			if (cause_is_noanswer(cause) && p->cfnr_active) {
				mm_divert(session, gen, p, p->cfnr_target, 408, &cur, history, sizeof(history), &diversions);
				continue;
			}
		}
		if (term && (cause_is_busy(cause) || cause_is_noanswer(cause))) {
			const char *pai = switch_channel_get_variable(channel, "mmtel_pai");
			if (zstr(pai)) pai = switch_channel_get_variable(channel, "caller_id_number");
			if (!zstr(pai)) {
				char ctmp[256], caller_impu[256];
				mmtel_session_profile_t caller_profile;
				mm_wrap_identity_uri(pai, gen->st.default_domain, ctmp, sizeof(ctmp));
				mm_profile_canonicalize_impu(ctmp, caller_impu, sizeof(caller_impu));
				if (mm_profile_get(session, gen, caller_impu, &caller_profile) == SWITCH_STATUS_SUCCESS &&
					((cause_is_busy(cause) && caller_profile.ccbs_active) ||
					 (cause_is_noanswer(cause) && caller_profile.ccnr_active))) {
					const char *served = switch_channel_get_variable(channel, "mmtel_served_impu");
					mm_ccbs_register(caller_impu, served, cur.number, gen->st.ccbs_recall_window);
				}
			}
		}
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_ROUTE_FAIL cause=%s diversions=%d\n",
						  switch_channel_cause2str(cause), diversions);
		{
			const char *aid = cause_is_busy(cause) ? "busy" : "unavailable";
			mm_media_announce(session, gen, aid);   /* best-effort failure announcement */
		}
		mm_charging_stop(session);   /* close the reservation (CCR-T, used=0) — call never connected */
		switch_channel_hangup(channel, cause);
		return SWITCH_STATUS_FALSE;
	}
}
