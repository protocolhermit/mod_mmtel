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

#include <switch.h>
#include <ctype.h>
#include "mm_redis.h"
#include "mm_config.h"
#include "mm_analysis.h"
#include "mm_sync.h"
#include "mm_profile.h"
#include "mm_services.h"
#include "mm_charging.h"
#include "mm_supp.h"
#include "mm_anchor.h"
#include "mm_ccbs.h"
#include "mm_transfer.h"
#include "mm_media.h"
#include "mm_resolve.h"
#include "mm_reg.h"
#include "mm_emerg.h"
#include "mm_stir.h"
#include "mm_roam.h"
#include "mm_li.h"
#include "mm_imssf.h"
#include "mm_ics.h"
#include "mm_identity.h"
#include "mm_hook.h"
#include "mm_hook_json.h"

SWITCH_MODULE_LOAD_FUNCTION(mod_mmtel_load);
SWITCH_MODULE_SHUTDOWN_FUNCTION(mod_mmtel_shutdown);
SWITCH_MODULE_DEFINITION(mod_mmtel, mod_mmtel_load, mod_mmtel_shutdown, NULL);

struct mm_globals {
	switch_memory_pool_t *pool;
};
struct mm_globals mm_globals;

static const char *mm_var2(switch_channel_t *channel, const char *first, const char *second)
{
	const char *v = switch_channel_get_variable(channel, first);
	if (zstr(v) && second) v = switch_channel_get_variable(channel, second);
	return v;
}

SWITCH_STANDARD_APP(mmtel_inbound_function)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	mm_cfg_gen_t *gen;
	mmtel_session_profile_t profile;
	mm_analysis_result_t caller_res, callee_res;
	int term = 1;
	int dry_run;
	char impu[256];
	const char *pani, *caller_raw, *callee_raw;

	if (!zstr(data) && strstr(data, "direction=orig")) term = 0;
	dry_run = switch_true(switch_channel_get_variable(channel, "mmtel_dry_run"));

	if (!(gen = mm_config_acquire()) || !gen->analysis) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_ERROR,
						  "mmtel: no config/number-analysis available\n");
		if (gen) mm_config_release(gen);
		switch_channel_hangup(channel, SWITCH_CAUSE_NORMAL_TEMPORARY_FAILURE);
		return;
	}

	pani = mm_var2(channel, "mmtel_pani", "sip_h_P-Access-Network-Info");
	caller_raw = mm_var2(channel, "mmtel_pai", "caller_id_number");
	callee_raw = mm_var2(channel, "mmtel_req_uri", "sip_req_uri");
	if (zstr(callee_raw)) callee_raw = switch_channel_get_variable(channel, "destination_number");
	if (zstr(caller_raw)) caller_raw = "anonymous";
	if (zstr(callee_raw)) callee_raw = "";

	/* SRVCC / reverse-SRVCC / emergency-SRVCC (EATF): the MSC/EATF targets one of the configured
	 * transfer R-URIs. Match on the user-part (the injected R-URI's domain/port differ from the
	 * configured URI), correlate to the anchored call by served user (PAI), and swap per direction. */
	{
		const struct { const char *uri; mm_xfer_dir_t dir; int emerg; int gated; } trig[] = {
			{ gen->st.stn_sr,      MM_XFER_PS_TO_CS, 0, 1 },
			{ gen->st.reverse_stn, MM_XFER_CS_TO_PS, 0, 1 },
			{ gen->st.e_stn_sr,    MM_XFER_PS_TO_CS, 1, gen->st.eatf },
		};
		size_t ti;
		for (ti = 0; ti < sizeof(trig) / sizeof(trig[0]); ti++) {
			char stn_user[128] = "";
			const char *u = trig[ti].uri;
			char *at;
			if (!trig[ti].gated || zstr(u) || zstr(callee_raw)) continue;
			if (!strncasecmp(u, "sip:", 4)) u += 4;
			else if (!strncasecmp(u, "sips:", 5)) u += 5;
			else if (!strncasecmp(u, "tel:", 4)) u += 4;
			switch_copy_string(stn_user, u, sizeof(stn_user));
			if ((at = strchr(stn_user, '@'))) *at = '\0';
			if (zstr(stn_user) || !switch_stristr(stn_user, callee_raw)) continue;
			{
				const char *pai = mm_var2(channel, "mmtel_pai", "sip_P-Asserted-Identity");
				char simpu[256];
				mm_srvcc_xfer_t xfer = { trig[ti].dir, trig[ti].emerg };
				mm_profile_canonicalize_impu(zstr(pai) ? "" : pai, simpu, sizeof(simpu));
				if (mm_anchor_srvcc(session, gen, simpu, &xfer) != SWITCH_STATUS_SUCCESS)
					switch_channel_hangup(channel, SWITCH_CAUSE_NO_ROUTE_DESTINATION);   /* 404 */
				mm_config_release(gen);
				return;
			}
		}
	}

	/* served user: term -> Request-URI, orig -> P-Asserted-Identity */
	{
		char tmp[256];
		const char *served = term ? callee_raw : caller_raw;
		mm_wrap_identity_uri(served, gen->st.default_domain, tmp, sizeof(tmp));
		mm_profile_canonicalize_impu(tmp, impu, sizeof(impu));
	}

	/* ICS I2/Gm: recognize CS-origination-via-MSC-Server by trunk identity. The dialplan
	 * already routes this trunk's traffic as direction=orig; this only sets the flag later
	 * code (anchoring gate, ECT, CONF) consults. */
	mm_ics_i2_check(session, gen, impu);

	mm_emerg_result_t emerg;
	mm_emerg_classify(session, gen, callee_raw, &emerg);

	mm_li_warrant_t liw;
	memset(&liw, 0, sizeof(liw));
	{
		char peer_impu[256] = "";
		const char *peer_raw = term ? caller_raw : callee_raw;
		if (!zstr(peer_raw)) {
			char ptmp[256];
			mm_wrap_identity_uri(peer_raw, gen->st.default_domain, ptmp, sizeof(ptmp));
			mm_profile_canonicalize_impu(ptmp, peer_impu, sizeof(peer_impu));
		}
		if (mm_li_check(gen, impu, peer_impu, &liw) != MM_LI_NONE) {
			/* Internal (non-sip_h_) var: reaches the ANSWER/HANGUP events + supp-service points to
			 * re-find the warrant; never renders into an outbound SIP header (same idiom as
			 * variable_mmtel_served_impu). liid is the only LI var any consumer reads. */
			switch_channel_set_variable(channel, "mmtel_li_liid", liw.liid);
			mm_li_iri(gen, liw.liid, "setup", NULL);   /* X2: session-setup IRI */
		}
	}

	/* ON_INVITE: earliest useful point. The served IMPU is known but the Sh
	 * dip has not happened, so user_data is absent -- a handler that rejects
	 * here saves the HSS round trip entirely. */
	if (mm_hook_run(session, gen, MM_HOOK_ON_INVITE, NULL) == MM_HOOK_TERM_STOP) {
		mm_config_release(gen);
		return;
	}

	if (mm_profile_get(session, gen, impu, &profile) != SWITCH_STATUS_SUCCESS) {
		mm_config_release(gen);
		switch_channel_hangup(channel, SWITCH_CAUSE_NORMAL_TEMPORARY_FAILURE);
		return;
	}

	mm_analysis_run(gen->analysis, caller_raw, 0, profile.call_source, pani, &caller_res);
	mm_analysis_run(gen->analysis, callee_raw, 1, profile.call_source, pani, &callee_res);

	switch_channel_set_variable(channel, "mmtel_caller_e164", caller_res.number);
	switch_channel_set_variable(channel, "mmtel_callee_e164", callee_res.number);
	switch_channel_set_variable(channel, "mmtel_caller_category", caller_res.category);
	switch_channel_set_variable(channel, "mmtel_call_category", callee_res.category);
	switch_channel_set_variable(channel, "mmtel_lrn", callee_res.lrn);
	switch_channel_set_variable(channel, "mmtel_npdi", callee_res.npdi ? "yes" : "");
	switch_channel_set_variable(channel, "mmtel_original_callee", callee_res.digits);
	switch_channel_set_variable(channel, "mmtel_user_location", callee_res.location);
	switch_channel_set_variable(channel, "mmtel_dn_set", callee_res.dn_set);
	if (callee_res.entry_id) {
		char buf[32];
		switch_channel_set_variable(channel, "mmtel_dn_tags", callee_res.tags);
		switch_snprintf(buf, sizeof(buf), "%d", callee_res.entry_priority);
		switch_channel_set_variable(channel, "mmtel_dn_priority", buf);
		switch_snprintf(buf, sizeof(buf), "%lld", (long long)callee_res.entry_id);
		switch_channel_set_variable(channel, "mmtel_dn_entry_id", buf);
		switch_channel_set_variable(channel, "mmtel_dn_match_type",
			callee_res.entry_match_type == MM_NA_EXACT  ? "exact"  :
			callee_res.entry_match_type == MM_NA_PREFIX ? "prefix" :
			callee_res.entry_match_type == MM_NA_RANGE  ? "range"  : "regex");
		{
			uint32_t i;
			for (i = 0; i < callee_res.attr_count; i++) {
				char name[96];
				char sane[64];
				size_t si = 0;
				const char *k = callee_res.attrs[i].akey;
				/* Sanitise to [A-Za-z0-9_]: an operator-supplied key must not
				 * be able to produce a variable name that shadows one of ours. */
				for (; *k && si < sizeof(sane) - 1; k++) {
					sane[si++] = (isalnum((unsigned char)*k) || *k == '_') ? *k : '_';
				}
				sane[si] = '\0';
				if (!si) continue;
				switch_snprintf(name, sizeof(name), "mmtel_meta_%s", sane);
				switch_channel_set_variable(channel, name, callee_res.attrs[i].avalue);
			}
		}
	}
	if (profile.aoc_active)   /* AoC provisioned: pass enabled sub-types to mm_aoc_send */
		switch_channel_set_variable(channel, "mmtel_aoc", profile.aoc_type);

	if (term) {
		mm_resolve_result_t rr;
		mm_resolve_run(gen, &callee_res, &rr);
		/* callee_res.npdi holds the upstream-carry value (mm_resolve_run takes const, cannot mutate it):
		 * an upstream dip already made the LRN the analysis subject, so skip a redundant re-analysis. */
		if ((rr.hit_kind == MM_RESOLVE_LNP || rr.hit_kind == MM_RESOLVE_BOTH) && !callee_res.npdi) {
			/* mmtel_original_callee already holds the dialled DN (set above); re-analyse on the RN
			 * so barring/CDIV/route all use the ported number. */
			mm_analysis_run(gen->analysis, rr.rn, 1, profile.call_source, pani, &callee_res);
			switch_channel_set_variable(channel, "mmtel_callee_e164", callee_res.number);
			switch_channel_set_variable(channel, "mmtel_call_category", callee_res.category);
			switch_channel_set_variable(channel, "mmtel_lrn", rr.rn);
			switch_channel_set_variable(channel, "mmtel_npdi", "yes");
		}
		if (!zstr(rr.routed_uri))
			switch_channel_set_variable(channel, "mmtel_enum_target", rr.routed_uri);
	} else if (gen->identity.orig_lnp_enabled) {
		mm_resolve_result_t rr;
		memset(&rr, 0, sizeof(rr));
		mm_resolve_lnp(gen, &callee_res, gen->identity.orig_lnp_enabled,
		              gen->identity.orig_lnp_trig_cat, gen->identity.orig_lnp_trig_prefix, &rr);
		if (rr.hit_kind == MM_RESOLVE_LNP && !callee_res.npdi) {
			char dialed[MM_NUM];
			/* callee_res.number is already E.164-normalized by the first mm_analysis_run
			 * pass (na-plan rewrite), same value mm_resolve_lnp used as the dip key --
			 * capture it before re-analysis overwrites it with the RN. */
			switch_copy_string(dialed, callee_res.number, sizeof(dialed));
			mm_analysis_run(gen->analysis, rr.rn, 1, profile.call_source, pani, &callee_res);
			switch_channel_set_variable(channel, "mmtel_callee_e164", callee_res.number);
			switch_channel_set_variable(channel, "mmtel_call_category", callee_res.category);
			switch_channel_set_variable(channel, "mmtel_lrn", rr.rn);
			switch_channel_set_variable(channel, "mmtel_npdi", "yes");
			if (gen->identity.orig_lnp_splice_ruri) {
				char spliced[MM_NUM * 2 + 16];
				mm_resolve_splice_ruri(dialed, rr.rn, spliced, sizeof(spliced));
				switch_channel_set_variable(channel, "mmtel_orig_ruri", spliced);
			}
		}
	}

	mm_roam_result_t roam;
	mm_roam_classify(session, gen, &profile, &roam);

	/* STI-VS: verify inbound Identity on terminating calls, stamp a non-blocking verstat (SP8).
	 * Delivery of verstat into the terminating UE's P-Asserted-Identity (coordinated with SP1 OIR
	 * and SP3 TIR privacy handling) is a deliberate follow-up deferred from SP8 — see below. */
	if (term && gen->stir.vs_enabled) {
		const char *idh = switch_channel_get_variable(channel, "sip_Identity");
		char attest[8] = "", reason[24] = "";
		if (zstr(idh)) idh = switch_channel_get_variable(channel, "sip_h_Identity");
		/* dest_tn is the called party (PASSporT dest.tn); caller_res.number is the calling party. */
		mm_stir_verstat_t v = mm_stir_verify(gen, NULL, idh ? idh : "",
		                                     callee_res.number,
		                                     attest, sizeof(attest), reason, sizeof(reason));
		const char *vs = (v == MM_STIR_VS_PASSED) ? "passed"
		               : (v == MM_STIR_VS_NONE)   ? "no-tn-validation"
		               :                             "failed";
		switch_channel_set_variable(channel, "mmtel_verstat", vs);
		/* ponytail: deliberately NOT setting sip_rh_P-Asserted-Identity here — SP1 OIR and SP3 TIR
		 * already own that header for privacy-restricted calls; clobbering it risks a privacy
		 * regression. Inject verstat into the terminating P-Asserted-Identity in a follow-up SP
		 * coordinated with OIR/TIR. */
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			"MM_STIR verify verstat=%s reason=%s attest=%s\n",
			vs, zstr(reason) ? "-" : reason, zstr(attest) ? "-" : attest);
	}

	/* Spam-analytics reroute (SP8 Task 6): skip for emergency/MPS — never divert a priority call. */
	if (term && gen->stir.spam_configured &&
	    zstr(switch_channel_get_variable(channel, "mmtel_emergency")) &&
	    zstr(switch_channel_get_variable(channel, "mmtel_mps"))) {
		int score = 0;
		if (mm_stir_spam_check(gen, NULL, caller_res.number, &score)) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
				"MM_STIR spam score=%d action=%s\n", score, gen->stir.spam_action);
			if (!strcasecmp(gen->stir.spam_action, "announce")) {
				mm_media_announce(session, gen, gen->stir.spam_announce_id);
				switch_core_session_execute_application(session, "respond", "480 Temporarily Unavailable");
				switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);
			} else if (!zstr(gen->stir.spam_target)) {
				/* Validate operator-configured URI (mirrors uri_safe in mm_resolve.c). */
				const char *t = gen->stir.spam_target;
				int safe = (!strncasecmp(t, "sip:", 4) || !strncasecmp(t, "sips:", 5) || !strncasecmp(t, "tel:", 4))
				           && t[strcspn(t, ",|{}[]<>\\'\" \t\r\n")] == '\0';
				if (safe) {
					switch_channel_set_variable(channel, "mmtel_enum_target", t);
					mm_services_route(session, gen, &profile, &callee_res, term);
				} else {
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
						"MM_STIR spam target unsafe, rejecting: %s\n", t);
					switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);
				}
			} else {
				switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);
			}
			mm_config_release(gen);
			return;
		}
	}

	/* PRE_ROUTING: the primary hook. Everything the handler could want is
	 * known -- profile, analysis, ENUM/LNP, roaming, STIR verstat -- and the
	 * barring verdict and routing have not happened yet. */
	if (mm_hook_run(session, gen, MM_HOOK_PRE_ROUTING,
	                mm_profile_user_data(channel))
	    == MM_HOOK_TERM_STOP) {
		mm_config_release(gen);
		return;
	}

	{
		int anonymous = mm_services_caller_anonymous(channel);
		const char *peer_e164 = term ? caller_res.number : callee_res.number;
		const char *peer_cat = term ? caller_res.category : callee_res.category;
		int bypass = (emerg.cls == MM_EMERG_EMERGENCY) ||
		             (emerg.cls == MM_EMERG_MPS && gen->emerg.mps_bypass_barring);
		mm_svc_verdict_t verdict = bypass ? MM_SVC_ALLOW :
			mm_services_check_barring(&profile, term, peer_e164, peer_cat, anonymous);
		const char *ev = switch_channel_get_variable(channel, "mmtel_emergency");
		const char *mv = switch_channel_get_variable(channel, "mmtel_mps");
		mm_services_apply_oir(channel, &profile);

		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			"MM_PIPE dir=%s impu=%s found=%d cs=%s loc=%s set=%s caller=%s/%s callee=%s/%s cfu=%d:%s cfb=%d cfnr=%d oir=%d inbar=%d outbar=%d verdict=%s anon=%d cw=%d aoc=%d srvcc=%d tir=%d tip=%d ect=%d emerg=%s mps=%s\n",
			term ? "term" : "orig", impu, profile.found, profile.call_source,
			callee_res.location, callee_res.dn_set,
			caller_res.number, caller_res.category, callee_res.number, callee_res.category,
			profile.cfu_active, profile.cfu_target, profile.cfb_active, profile.cfnr_active,
			profile.oir_active, profile.in_bar_active, profile.out_bar_active,
			verdict == MM_SVC_ALLOW ? "allow" : (verdict == MM_SVC_REJECT_433 ? "433" : "603"),
			anonymous, profile.cw_active, profile.aoc_active,
			profile.srvcc_eligible, profile.tir_active, profile.tip_subscribed, profile.ect_allowed,
			zstr(ev) ? "-" : ev, zstr(mv) ? "-" : mv);

		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_HOLD subscribed=%d\n", profile.hold_subscribed);

		if (verdict != MM_SVC_ALLOW) {
			if (!dry_run) {
				const char *id = (verdict == MM_SVC_REJECT_433) ? "acr" : "barred";
				const char *resp = (verdict == MM_SVC_REJECT_433)
					? "433 Anonymity Disallowed" : "603 Decline";
				mm_media_announce(session, gen, id);   /* early-media announcement if configured */
				switch_core_session_execute_application(session, "respond", resp);
				switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);
				mm_li_iri_ch(session, gen, "supp-service:barring");   /* IRI only on a real reject, not a dry_run probe */
				mm_imssf_fire(session, gen, MM_IMSSF_DP_SS, "barring");
			}
			mm_config_release(gen);
			return;
		}
	}

	if (!term && profile.cug_active && !profile.cug_outgoing_access) {
		mmtel_session_profile_t dest_profile;
		char dest_tmp[256], dest_impu[256];
		int cug_ok;
		mm_wrap_identity_uri(callee_raw, gen->st.default_domain, dest_tmp, sizeof(dest_tmp));
		mm_profile_canonicalize_impu(dest_tmp, dest_impu, sizeof(dest_impu));
		cug_ok = (mm_profile_get(session, gen, dest_impu, &dest_profile) != SWITCH_STATUS_SUCCESS || !dest_profile.found)
			? 1   /* Sh fetch failed (hard-reject policy) or genuinely no data for this destination: fail open, same convention as mm_reg_reachability's UNKNOWN-is-reachable */
			: (dest_profile.cug_active && !strcasecmp(dest_profile.cug_group_id, profile.cug_group_id));
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_CUG group=%s dest=%s allow=%d\n", profile.cug_group_id, dest_impu, cug_ok);
		if (!cug_ok) {
			if (!dry_run) {
				switch_core_session_execute_application(session, "respond", "603 Decline");
				switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);
			}
			mm_config_release(gen);
			return;
		}
	}

	if (dry_run) {
		mm_config_release(gen);
		return;
	}

	/* Registration-state gating: reachability + busy snapshot BEFORE counting this call. */
	switch_channel_set_variable(channel, "mmtel_served_impu", impu);
	switch_channel_set_variable(channel, "mmtel_direction", term ? "term" : "orig");
	if (profile.camel_active) {
		switch_channel_set_variable(channel, "mmtel_camel_active", "1");
		if (!zstr(profile.camel_service_key))
			switch_channel_set_variable(channel, "mmtel_camel_service_key", profile.camel_service_key);
	}
	if (term) {
		int busy = mm_reg_dialog_count(impu) >= 1;
		switch_channel_set_variable(channel, "mmtel_callee_busy", busy ? "1" : "0");
	}
	mm_reg_dialog_incr(impu, gen->st.dialog_count_ttl);
	switch_channel_set_variable(channel, "mmtel_dlg_impu", impu);

	{
		int emerg_anchor = gen->st.eatf &&
		    !zstr(switch_channel_get_variable(channel, "mmtel_emergency"));
		/* ICS I2: no local media leg exists to anchor at all (TS 23.292 §6.3, signaling-only) --
		 * skip every anchor trigger, not just mm_anchor_needs(). Corollary: LI content-of-
		 * communication (X3) is unavailable for I2 calls; only IRI (X2) applies. */
		int i2 = switch_true(switch_channel_get_variable(channel, "mmtel_i2_origination"));
		/* mod_atcf (visited-network ATCF/ATGW, sibling repo) already anchors this call's
		 * access leg when present -- isc is already an implicitly-trusted interface (PAI is
		 * parsed verbatim on it with no extra check), so this header needs no separate trust
		 * gate. See mm_anchor_needs() for the narrow suppression this drives. */
		int atcf_anchored = switch_true(switch_channel_get_variable(channel, "sip_h_X-ATCF-Anchor"));
		/* MODIFY_SDP: a tap needs FS to own the media, so a tap request is an
		 * anchor trigger in its own right, exactly like an iri+cc warrant. */
		const char *media_tap = switch_channel_get_variable(channel, "mmtel_hook_media_tap");
		if (atcf_anchored) {
			switch_channel_set_variable(channel, "mmtel_atcf_anchor", "1");
			if (profile.srvcc_eligible)
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
				                  "MM_ATCF_DEFER impu=%s reason=srvcc-owned-by-atcf\n", impu);
		}
		if (!i2 && (mm_anchor_needs(&profile, atcf_anchored) || roam.needs_anchor ||
		            liw.scope == MM_LI_IRI_CC || emerg_anchor || !zstr(media_tap))) {
			switch_channel_set_variable(channel, "mmtel_anchor", "1");
			switch_channel_set_variable(channel, "mmtel_node_id", gen->st.node_id);
			if (emerg_anchor) switch_channel_set_variable(channel, "mmtel_emerg_anchor", "1");
			/* mmtel_served_impu already set unconditionally above (line ~174) */
			/* Export call_source so the REFER handler can re-analyse the transfer target
			 * (ponytail: stored on channel, available as event header variable_mmtel_call_source). */
			switch_channel_set_variable(channel, "mmtel_call_source", profile.call_source);
			{
				const char *cat_tone = NULL;
				if (profile.cat_active) {
					int ci;
					for (ci = 0; ci < profile.cat_count; ci++) {
						if (mm_services_bar_rule_hits(&profile.cat_rules[ci], caller_res.number,
													  caller_res.category, mm_services_caller_anonymous(channel))) {
							cat_tone = profile.cat_tones[ci];
							break;
						}
					}
				}
				if (cat_tone && !zstr(cat_tone)) {
					switch_channel_set_variable(channel, "mmtel_prbt", cat_tone);
					switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
									  "MM_CAT active=1 tone=%s\n", cat_tone);
				} else if (profile.prbt_active && !zstr(profile.prbt_code)) {
					switch_channel_set_variable(channel, "mmtel_prbt", profile.prbt_code);
				} else if (profile.network_ringback) {
					switch_channel_set_variable(channel, "mmtel_rbt", "1");
				}
			}
			if (liw.scope == MM_LI_IRI_CC)
				mm_li_cc_attach(session, gen, &liw);   /* X3: fork media on the anchored leg */
			/* Independent of the LI tap above: different sink dir + name prefix, so
			 * FreeSWITCH's per-path "already recording" guard lets both coexist. */
			if (!zstr(media_tap))
				mm_hook_media_tap_attach(session, gen, media_tap);   /* MODIFY_SDP tap */
		}
	}

	/* CONF (TS 24.605): a call to the conference-factory URI joins a local mod_conference room
	 * instead of the normal route — dispatched here so barring/ACR still gate it and the leg is
	 * charged like a normal call leg. */
	if (mm_supp_is_conf(gen, callee_raw)) {
		mm_supp_conf_route(session, gen, callee_raw);
		mm_config_release(gen);
		return;
	}

	/* STI-AS: sign originating calls (SP8). Skipped for emergency to avoid delaying the session;
	 * pre-arm the Identity header for the egress originate (like OIR privacy). */
	if (!term && gen->stir.as_enabled) {
		char idh[2048] = "";
		const char *e164_orig = switch_channel_get_variable(channel, "mmtel_caller_e164");
		const char *e164_dest = switch_channel_get_variable(channel, "mmtel_callee_e164");
		if (mm_stir_sign(gen, e164_orig, e164_dest, idh, sizeof(idh)) == SWITCH_STATUS_SUCCESS) {
			switch_channel_set_variable(channel, "mmtel_identity", idh);
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
				"MM_STIR sign attest=%s orig=%s dest=%s\n", gen->stir.as_attest, e164_orig, e164_dest);
		}
	}

	mm_imssf_fire(session, gen, MM_IMSSF_DP_SETUP, "pre-route");

	/* PRE_ANSWER: the last synchronous moment before hand-off to routing.
	 * Not a pre-200-OK gate -- FreeSWITCH event handlers are notifications,
	 * not interceptors, so once the far leg is bridged the module cannot
	 * hold its SIP response. */
	if (mm_hook_run(session, gen, MM_HOOK_PRE_ANSWER,
	                mm_profile_user_data(channel))
	    == MM_HOOK_TERM_STOP) {
		mm_config_release(gen);
		return;
	}

	mm_services_route(session, gen, &profile, &callee_res, term);
	mm_config_release(gen);
}

SWITCH_STANDARD_API(mmtel_api_function)
{
	char *mydata, *argv[12] = { 0 };
	int argc;

	if (zstr(cmd)) {
		stream->write_function(stream, "-ERR usage: mmtel status|anchors|reload|na-sync|cfg-sync|flush_cache|analyze|mwi|register|unregister|reg|emerg|stir|roam|li|imssf|hook test <point>|ha probe\n");
		return SWITCH_STATUS_SUCCESS;
	}
	mydata = strdup(cmd);
	argc = switch_separate_string(mydata, ' ', argv, (sizeof(argv) / sizeof(argv[0])));

	if (!strcasecmp(argv[0], "status")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		stream->write_function(stream, "mod_mmtel: up\n");
		if (mm_redis_up()) stream->write_function(stream, "redis: connected (%s)\n", mm_redis_endpoint());
		else stream->write_function(stream, "redis: down (%s)\n", mm_redis_endpoint());
		if (mm_redis_ha_cluster()) {
			stream->write_function(stream,
				"ha: cluster=on active-dc=%s nodes-reachable=%d slot-coverage=%d/16384 failovers=%d\n",
				mm_redis_ha_active_dr() ? "dr" : "primary",
				mm_redis_ha_nodes_reachable(), mm_redis_ha_slot_coverage(),
				mm_redis_ha_failover_count());
		} else {
			stream->write_function(stream, "ha: cluster=off\n");
		}
		if (gen) {
			stream->write_function(stream,
				"config: source=%s scscf-gateway=%s profile-cache-ttl=%d max-diversions=%d no-reply-timer=%d on-hss-failure=%s on-ocs-failure=%s default-domain=%s\n",
				gen->source, gen->st.scscf_gateway, gen->st.profile_cache_ttl,
				gen->st.max_diversions, gen->st.no_reply_timer,
				gen->st.on_hss_failure, gen->st.on_ocs_failure, gen->st.default_domain);
			stream->write_function(stream, "conference: mode=%s factory-match=%s room-prefix=%s\n",
				mm_media_mode(gen), gen->st.conf_factory_match, gen->st.conf_room_prefix);
			if (gen->analysis) mm_analysis_status(gen->analysis, stream);
			stream->write_function(stream, "config: revision=%lld dsn=%s\n",
			                       (long long)gen->cfg_revision,
			                       zstr(gen->cfg_dsn) ? "(none)" : gen->cfg_dsn);
			mm_sync_status(stream);
			mm_resolve_status(gen, stream);
			{
				mm_emerg_cfg_t *e = &gen->emerg;
				char nslist[128] = ""; int i; size_t u = 0;
				for (i = 0; i < e->mps_ns_count; i++)
					u += (size_t)switch_snprintf(nslist + u, sizeof(nslist) - u, "%s%s", i ? "," : "", e->mps_ns[i]);
				{
					uint32_t eh = 0, mh = 0, ce = 0;
					mm_emerg_counts(&eh, &mh);
					mm_charging_counts(&ce);
					stream->write_function(stream,
						"emergency: numbers=%d urn=%s charge=%s marker=%s mps=%s bypass-charging-deny=%s hits=e/%u mps/%u mps-exempt/%u\n",
						e->number_count, e->urn_prefix, e->charge ? "on" : "off",
						zstr(e->marker_var) ? "-" : e->marker_var,
						e->mps_ns_count ? nslist : "-",
						e->mps_bypass_charging_deny ? "on" : "off", eh, mh, ce);
				}
			}
			{
				uint32_t s_t = 0, s_r = 0, s_e = 0, s_a = 0, s_v = 0;
				mm_anchor_counts(&s_t, &s_r, &s_e, &s_a, &s_v);
				stream->write_function(stream,
					"srvcc: handovers=%u reverse=%u emergency=%u alerting=%u video=%u eatf=%s\n",
					s_t, s_r, s_e, s_a, s_v, gen->st.eatf ? "on" : "off");
			}
			{
				mm_roam_cfg_t *rm = &gen->roam;
				if (rm->configured) {
					uint32_t rl = 0, rt = 0, rh = 0;
					mm_roam_counts(&rl, &rt, &rh);
					stream->write_function(stream,
						"roaming: mode=%s home=%s default=%s partners=%d hits=lbo/%u trf/%u home/%u\n",
						rm->mode, zstr(rm->home_network_id) ? "-" : rm->home_network_id,
						rm->default_policy, rm->entry_count, rl, rt, rh);
				}
			}
			{
				mm_stir_cfg_t *s = &gen->stir;
				uint32_t sg = 0, pa = 0, fa = 0, sm = 0;
				mm_stir_counts(&sg, &pa, &fa, &sm);
				if (s->configured)
					stream->write_function(stream,
						"stir: mode=%s as=%s/%s vs=%s certs=%d spam=%s/%d hits=sign/%u pass/%u fail/%u spam/%u\n",
						s->mode, s->as_enabled ? "on" : "off", s->as_attest,
						s->vs_enabled ? "on" : "off", s->vs_cert_count,
						s->spam_configured ? s->spam_action : "-", s->spam_threshold,
						sg, pa, fa, sm);
				else
					stream->write_function(stream, "stir: not-configured\n");
			}
			{
				mm_li_cfg_t *l = &gen->li;
				if (l->configured) {
					uint32_t li_iri = 0, li_cc = 0;
					mm_li_counts(&li_iri, &li_cc);
					stream->write_function(stream,
						"li: mode=%s warrants=%d hits=iri/%u cc/%u\n",
						l->mode, mm_li_warrant_count(), li_iri, li_cc);
				}
			}
			{
				mm_imssf_cfg_t *m = &gen->imssf;
				if (m->configured) {
					uint32_t c[MM_IMSSF_DP_COUNT] = { 0 };
					mm_imssf_counts(c);
					stream->write_function(stream,
						"imssf: enabled=%s armed=setup/%d,answer/%d,disconnect/%d,ss/%d require-subscription=%s hits=s/%u,a/%u,d/%u,ss/%u\n",
						m->enabled ? "on" : "off",
						m->arm[0], m->arm[1], m->arm[2], m->arm[3],
						m->require_subscription ? "on" : "off",
						c[0], c[1], c[2], c[3]);
				}
			}
			{
				uint32_t tc = 0, tp = 0, i2h = 0;
				mm_ics_counts(&tc, &tp, &i2h);
				stream->write_function(stream,
					"ics: cs-gateway=%s msc-server-trunk=%s hits=tads-cs/%u,tads-ps/%u,i2/%u\n",
					zstr(gen->st.cs_gateway) ? "-" : gen->st.cs_gateway,
					zstr(gen->ics.msc_server_trunk) ? "-" : gen->ics.msc_server_trunk,
					tc, tp, i2h);
			}
			mm_hook_status(stream, gen);
			mm_config_release(gen);
		} else {
			stream->write_function(stream, "config: none\n");
		}
		mm_anchor_status(stream);
		mm_media_status(stream);
	} else if (!strcasecmp(argv[0], "anchors")) {
		mm_anchor_status(stream);
	} else if (!strcasecmp(argv[0], "analyze")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		const char *number = argv[1];
		const char *cs = NULL, *pani = NULL;
		int is_called = 1;
		int want_cands = 0;
		int i;
		mm_analysis_result_t res;

		if (!gen || !gen->analysis || zstr(number)) {
			stream->write_function(stream, "-ERR analyze unavailable (missing number or no number-analysis config)\n");
			if (gen) mm_config_release(gen);
		} else {
			for (i = 2; i < argc; i++) {
				if (!strcasecmp(argv[i], "calling")) is_called = 0;
				else if (!strcasecmp(argv[i], "called")) is_called = 1;
				else if (!strncasecmp(argv[i], "call-source=", 12)) cs = argv[i] + 12;
				else if (!strncasecmp(argv[i], "pani=", 5)) pani = argv[i] + 5;
				else if (!strcasecmp(argv[i], "candidates")) want_cands = 1;
			}
			mm_analysis_run(gen->analysis, number, is_called, cs, pani, &res);
			stream->write_function(stream,
				"number=%s digits=%s lrn=%s npdi=%d location=%s dn_set=%s member=%d plan=%s rule=%d normalized=%s category=%s\n",
				number, res.digits, res.lrn, res.npdi, res.location, res.dn_set,
				res.member, res.plan, res.rule_index, res.number, res.category);
			if (res.entry_id) {
				uint32_t i;
				stream->write_function(stream,
					"  winner: entry_id=%lld priority=%d match_type=%s tags=%s\n",
					(long long)res.entry_id, res.entry_priority,
					res.entry_match_type == MM_NA_EXACT  ? "exact"  :
					res.entry_match_type == MM_NA_PREFIX ? "prefix" :
					res.entry_match_type == MM_NA_RANGE  ? "range"  : "regex",
					res.tags[0] ? res.tags : "(none)");
				for (i = 0; i < res.attr_count; i++) {
					stream->write_function(stream, "  meta: %s=%s\n",
						res.attrs[i].akey, res.attrs[i].avalue);
				}
			} else {
				stream->write_function(stream, "  winner: (no DN entry matched)\n");
			}
			if (want_cands) {
				mm_na_cand_t cands[32];
				uint32_t n = 0, c;
				mm_analysis_explain(gen->analysis, number, is_called, cs, pani,
				                    cands, 32, &n);
				if (!n) {
					stream->write_function(stream, "  candidates: (none)\n");
				}
				for (c = 0; c < n; c++) {
					stream->write_function(stream,
						"  candidate: source=%s entry_id=%lld priority=%d match_len=%d%s\n",
						cands[c].source, (long long)cands[c].id,
						cands[c].priority, cands[c].match_len,
						cands[c].winner ? "  <- WINNER" : "");
				}
				if (n > 1) {
					stream->write_function(stream,
						"  ordering: priority DESC, match_len DESC, entry_id ASC\n");
				}
			}
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "resolve") && argc >= 2) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		const char *number = argv[1];
		int is_called = 1;
		int orig = 0;
		const char *cs = "", *pani = "";
		mm_analysis_result_t res;
		mm_resolve_result_t rr;
		int i;
		for (i = 2; i < argc; i++) {
			if (!strcasecmp(argv[i], "calling")) is_called = 0;
			else if (!strcasecmp(argv[i], "called")) is_called = 1;
			else if (!strncasecmp(argv[i], "call-source=", 12)) cs = argv[i] + 12;
			else if (!strncasecmp(argv[i], "pani=", 5)) pani = argv[i] + 5;
			else if (!strcasecmp(argv[i], "direction=orig")) orig = 1;
		}
		if (!gen || !gen->analysis) { stream->write_function(stream, "-ERR no analysis config\n"); if (gen) mm_config_release(gen); return SWITCH_STATUS_SUCCESS; }
		mm_analysis_run(gen->analysis, number, is_called, cs, pani, &res);
		memset(&rr, 0, sizeof(rr));
		if (orig)
			mm_resolve_lnp(gen, &res, gen->identity.orig_lnp_enabled,
			               gen->identity.orig_lnp_trig_cat, gen->identity.orig_lnp_trig_prefix, &rr);
		else
			mm_resolve_run(gen, &res, &rr);
		stream->write_function(stream,
			"mode=%s lnp rn=%s npdi=%d enum uri=%s hit=%s\n",
			gen->identity.resolve_mode, rr.rn, rr.npdi, rr.routed_uri,
			rr.hit_kind == MM_RESOLVE_LNP ? "lnp" :
			rr.hit_kind == MM_RESOLVE_ENUM ? "enum" :
			rr.hit_kind == MM_RESOLVE_BOTH ? "both" : "none");
		if (res.entry_id) {
			uint32_t i;
			stream->write_function(stream,
				"  winner: entry_id=%lld priority=%d match_type=%s tags=%s\n",
				(long long)res.entry_id, res.entry_priority,
				res.entry_match_type == MM_NA_EXACT  ? "exact"  :
				res.entry_match_type == MM_NA_PREFIX ? "prefix" :
				res.entry_match_type == MM_NA_RANGE  ? "range"  : "regex",
				res.tags[0] ? res.tags : "(none)");
			for (i = 0; i < res.attr_count; i++) {
				stream->write_function(stream, "  meta: %s=%s\n",
					res.attrs[i].akey, res.attrs[i].avalue);
			}
		} else {
			stream->write_function(stream, "  winner: (no DN entry matched)\n");
		}
		mm_config_release(gen);
		return SWITCH_STATUS_SUCCESS;
	} else if (!strcasecmp(argv[0], "flush_cache")) {
		char pat[384];
		if (argv[1]) {
			switch_snprintf(pat, sizeof(pat), "%s:prof:%s", mm_redis_prefix(), argv[1]);
			if (mm_redis_del(pat) == SWITCH_STATUS_SUCCESS) stream->write_function(stream, "+OK flushed %s\n", argv[1]);
			else stream->write_function(stream, "-ERR redis unavailable\n");
		} else {
			int n;
			switch_snprintf(pat, sizeof(pat), "%s:prof:*", mm_redis_prefix());
			n = mm_redis_scan_del(pat);
			if (n >= 0) stream->write_function(stream, "+OK flushed %d\n", n);
			else stream->write_function(stream, "-ERR redis unavailable\n");
		}
	} else if (!strcasecmp(argv[0], "reload")) {
		char err[256] = "";
		if (mm_config_load_and_swap(0, err, sizeof(err)) == SWITCH_STATUS_SUCCESS) {
			stream->write_function(stream, "+OK reloaded\n");
		} else {
			stream->write_function(stream, "-ERR reload failed (%s), kept previous config\n", err);
		}
	} else if (!strcasecmp(argv[0], "na-sync")) {
		char err[256] = "";
		mm_sync_now(err, sizeof(err));
		if (err[0]) stream->write_function(stream, "-ERR sync failed (%s), kept previous index\n", err);
		else        stream->write_function(stream, "+OK synced\n");
	} else if (!strcasecmp(argv[0], "cfg-sync")) {
		char err[256] = "";
		mm_sync_now(err, sizeof(err));
		if (err[0]) stream->write_function(stream, "-ERR sync failed (%s), kept previous config\n", err);
		else        stream->write_function(stream, "+OK synced\n");
	} else if (!strcasecmp(argv[0], "mwi")) {
		const char *impu = argv[1], *waiting = NULL, *vnew = NULL, *vold = NULL, *acct = NULL;
		int i;
		for (i = 2; i < argc; i++) {
			if (!strncasecmp(argv[i], "messages-waiting=", 17)) waiting = argv[i] + 17;
			else if (!strncasecmp(argv[i], "voice-new=", 10)) vnew = argv[i] + 10;
			else if (!strncasecmp(argv[i], "voice-old=", 10)) vold = argv[i] + 10;
			else if (!strncasecmp(argv[i], "account=", 8)) acct = argv[i] + 8;
		}
		if (mm_supp_mwi(impu, waiting, vnew, vold, acct) == SWITCH_STATUS_SUCCESS)
			stream->write_function(stream, "+OK mwi %s\n", switch_str_nil(impu));
		else
			stream->write_function(stream, "-ERR mwi failed (need impu)\n");
	} else if (!strcasecmp(argv[0], "media")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (gen && argv[1] && !strcasecmp(argv[1], "test") && argv[2]) {
			mm_media_test(gen, argv[2], stream);
		} else {
			stream->write_function(stream, "-ERR usage: mmtel media test <id|prbt:code>\n");
		}
		if (gen) mm_config_release(gen);
	} else if (!strcasecmp(argv[0], "register")) {
		const char *impu = argv[1], *contact = NULL, *gruu = NULL, *q = NULL, *cid = NULL, *assoc = NULL;
		int expires = -1, i;
		for (i = 2; i < argc; i++) {
			if (!strncasecmp(argv[i], "contact=", 8)) contact = argv[i] + 8;
			else if (!strncasecmp(argv[i], "expires=", 8)) expires = atoi(argv[i] + 8);
			else if (!strncasecmp(argv[i], "gruu=", 5)) gruu = argv[i] + 5;
			else if (!strncasecmp(argv[i], "q=", 2)) q = argv[i] + 2;
			else if (!strncasecmp(argv[i], "call-id=", 8)) cid = argv[i] + 8;
			else if (!strncasecmp(argv[i], "associated=", 11)) assoc = argv[i] + 11;
		}
		if (zstr(impu) || zstr(contact)) { stream->write_function(stream, "-ERR usage: mmtel register <impu> contact=<uri> [expires=N gruu=<uri> q=.. call-id=.. associated=impu,impu]\n"); }
		else {
			/* mm_reg_register owns the reg-default-expires config lookup; 3600 is its no-config fallback. */
			mm_reg_register(impu, contact, gruu, q, cid, expires, assoc, 3600);
			stream->write_function(stream, "+OK register %s\n", impu);
		}
	} else if (!strcasecmp(argv[0], "unregister")) {
		if (zstr(argv[1])) stream->write_function(stream, "-ERR usage: mmtel unregister <impu> [contact=<uri>]\n");
		else { const char *contact = (argc > 2 && !strncasecmp(argv[2], "contact=", 8)) ? argv[2] + 8 : NULL;
		       mm_reg_unregister(argv[1], contact);
		       stream->write_function(stream, "+OK unregister %s\n", argv[1]); }
	} else if (!strcasecmp(argv[0], "reg")) {
		mm_reg_status(argv[1], stream);
	} else if (!strcasecmp(argv[0], "emerg")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (!gen) { stream->write_function(stream, "-ERR no config\n"); }
		else {
			const char *req = argv[1] ? argv[1] : "";
			const char *rp = NULL; int i;
			for (i = 2; i < argc; i++)
				if (!strncasecmp(argv[i], "rp=", 3)) rp = argv[i] + 3;
			mm_emerg_result_t r;
			mm_emerg_classify_raw(gen, req, req, rp, NULL, &r);
			if (r.cls == MM_EMERG_EMERGENCY) {
				stream->write_function(stream, "class=emergency subtype=%s ns=- priority=%d\n",
					zstr(r.subtype) ? "sos" : r.subtype, r.priority);
			} else if (r.cls == MM_EMERG_MPS) {
				stream->write_function(stream, "class=mps ns=%s priority=%d subtype=-\n",
					zstr(r.ns) ? "-" : r.ns, r.priority);
			} else {
				stream->write_function(stream, "class=none subtype=- ns=- priority=0\n");
			}
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "roam")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (!gen) { stream->write_function(stream, "-ERR no config\n"); }
		else {
			const char *vplmn = argv[1] ? argv[1] : "";
			int suppressed = 0, i;
			mm_roam_result_t r;
			for (i = 2; i < argc; i++)
				if (!strcasecmp(argv[i], "suppress=1")) suppressed = 1;
			mm_roam_classify_raw(gen, vplmn, suppressed, &r);
			stream->write_function(stream, "policy=%s vplmn=%s route=%s anchor=%d mode=%s\n",
				r.policy == MM_ROAM_LBO ? "lbo" : r.policy == MM_ROAM_TRF ? "trf" : "home",
				zstr(r.vplmn) ? "-" : r.vplmn, zstr(r.route) ? "-" : r.route,
				r.needs_anchor, gen->roam.mode);
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "stir") && argc >= 2) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (!gen) { stream->write_function(stream, "-ERR no config\n"); }
		else if (!strcasecmp(argv[1], "sign") && argc >= 4) {
			char idh[2048] = "";
			if (mm_stir_sign(gen, argv[2], argv[3], idh, sizeof(idh)) == SWITCH_STATUS_SUCCESS)
				stream->write_function(stream, "%s\n", idh);
			else
				stream->write_function(stream, "-ERR sign failed (as disabled or key not loaded)\n");
			mm_config_release(gen);
		} else if (!strcasecmp(argv[1], "verify") && argc >= 3) {
			char attest[8] = "", reason[24] = "";
			const char *dest = argc >= 4 ? argv[3] : "";
			mm_stir_verstat_t v = mm_stir_verify(gen, NULL, argv[2], dest,
			                                     attest, sizeof(attest), reason, sizeof(reason));
			const char *vs = v == MM_STIR_VS_PASSED ? "passed" : v == MM_STIR_VS_NONE ? "no-tn-validation" : "failed";
			stream->write_function(stream, "verstat=%s reason=%s attest=%s\n", vs, reason, zstr(attest) ? "-" : attest);
			mm_config_release(gen);
		} else {
			stream->write_function(stream, "-ERR usage: mmtel stir sign <orig> <dest> | verify <identity> [dest]\n");
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "li") && argc >= 2) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (!gen) {
			stream->write_function(stream, "-ERR no config\n");
		} else if (!gen->li.configured) {
			stream->write_function(stream, "-ERR lawful-intercept not configured\n");
			mm_config_release(gen);
		} else if (!strcasecmp(argv[1], "add") && argc >= 4) {
			char liid[64] = "", scope[16] = "iri", x2[64] = "", x3[64] = "";
			int i;
			for (i = 3; i < argc; i++) {
				if (!strncasecmp(argv[i], "liid=", 5))      switch_copy_string(liid, argv[i] + 5, sizeof(liid));
				else if (!strncasecmp(argv[i], "scope=", 6)) switch_copy_string(scope, argv[i] + 6, sizeof(scope));
				else if (!strncasecmp(argv[i], "x2=", 3))    switch_copy_string(x2, argv[i] + 3, sizeof(x2));
				else if (!strncasecmp(argv[i], "x3=", 3))    switch_copy_string(x3, argv[i] + 3, sizeof(x3));
			}
			if (mm_li_warrant_add(gen, argv[2], liid, scope, x2, x3) == SWITCH_STATUS_SUCCESS)
				stream->write_function(stream, "+OK warrant added\n");
			else
				stream->write_function(stream, "-ERR add failed (bad liid/ref or redis down)\n");
			mm_config_release(gen);
		} else if (!strcasecmp(argv[1], "remove") && argc >= 3) {
			if (mm_li_warrant_remove(argv[2]) == SWITCH_STATUS_SUCCESS)
				stream->write_function(stream, "+OK warrant removed\n");
			else
				stream->write_function(stream, "-ERR remove failed\n");
			mm_config_release(gen);
		} else if (!strcasecmp(argv[1], "list")) {
			if (argc >= 3 && !strcasecmp(argv[2], "admin")) {
				mm_li_warrant_list(stream);   /* admin-gated dump; ACL the API in production */
			} else {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
					"MM_LI list refused: missing admin gate\n");
				stream->write_function(stream,
					"-ERR admin-gated: use 'mmtel li list admin' (ACL the FS API in production)\n");
			}
			mm_config_release(gen);
		} else {
			stream->write_function(stream,
				"-ERR usage: mmtel li add <impu> liid=<id> scope=iri|iri+cc [x2=<ref> x3=<ref>] | remove <impu> | list admin\n");
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "imssf")) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (!gen) { stream->write_function(stream, "-ERR no config\n"); }
		else if (argv[1] && !strcasecmp(argv[1], "test") && argv[2]) {
			mm_imssf_dp_t dp = MM_IMSSF_DP_SETUP;
			int i;
			for (i = 3; i < argc; i++) {
				if      (!strcasecmp(argv[i], "dp=setup"))      dp = MM_IMSSF_DP_SETUP;
				else if (!strcasecmp(argv[i], "dp=answer"))     dp = MM_IMSSF_DP_ANSWER;
				else if (!strcasecmp(argv[i], "dp=disconnect")) dp = MM_IMSSF_DP_DISCONNECT;
				else if (!strcasecmp(argv[i], "dp=ss"))         dp = MM_IMSSF_DP_SS;
			}
			mm_imssf_test(gen, argv[2], dp, stream);
			mm_config_release(gen);
		} else {
			stream->write_function(stream, "-ERR usage: mmtel imssf test <impu> [dp=setup|answer|disconnect|ss]\n");
			mm_config_release(gen);
		}
	} else if (!strcasecmp(argv[0], "hook")) {
		if (argc >= 3 && !strcasecmp(argv[1], "test")) {
			mm_hook_point_t pt = mm_hook_point_from_str(argv[2]);
			mm_cfg_gen_t *gen = mm_config_acquire();
			if (!gen) {
				stream->write_function(stream, "-ERR no config\n");
			} else if (pt == MM_HOOK_POINT_MAX) {
				stream->write_function(stream, "-ERR unknown hook point %s\n", argv[2]);
				mm_config_release(gen);
			} else {
				const mm_hook_point_cfg_t *c = &gen->hook.entries[pt];
				if (!c->enabled) {
					stream->write_function(stream, "-ERR %s not enabled\n", argv[2]);
				} else {
					/* Calls mm_hook_http_post() directly rather than going through
					 * mm_hook_invoke() -- this is a manual diagnostic, so it must not
					 * touch the breaker or the live call/failure counters that
					 * mm_hook_status() reports. */
					char *resp = malloc((size_t)c->max_response_bytes + 1);
					const char *req =
						"{\"hook_point\":\"__TEST__\",\"hook_version\":1,"
						"\"call_context\":{\"session_uuid\":\"cli-test\"}}";
					if (!resp) {
						stream->write_function(stream, "-ERR alloc failed\n");
					} else {
						switch_status_t st = mm_hook_http_post(c, req, resp,
							(size_t)c->max_response_bytes);
						stream->write_function(stream, "url: %s\nrequest: %s\nresult: %s\nresponse: %s\n",
							c->url, req,
							st == SWITCH_STATUS_SUCCESS ? "ok" : "failed",
							st == SWITCH_STATUS_SUCCESS ? resp : "-");
						if (st == SWITCH_STATUS_SUCCESS) {
							mm_hook_plan_t plan;
							mm_hook_err_t e = mm_hook_json_parse_plan(resp, &plan);
							stream->write_function(stream, "plan: %s (%d actions)\n",
								mm_hook_err_str(e), plan.n);
						}
						switch_safe_free(resp);
					}
				}
				mm_config_release(gen);
			}
		} else {
			stream->write_function(stream, "-ERR usage: mmtel hook test <point>\n");
		}
	} else if (!strcasecmp(argv[0], "ha")) {
		if (argc >= 2 && !strcasecmp(argv[1], "probe")) {
			mm_redis_ha_probe();
			stream->write_function(stream, "ha: probe done, active-dc=%s\n",
				mm_redis_ha_active_dr() ? "dr" : "primary");
		} else {
			stream->write_function(stream, "-ERR usage: mmtel ha probe\n");
		}
	} else {
		stream->write_function(stream, "-ERR unknown subcommand\n");
	}
	switch_safe_free(mydata);
	return SWITCH_STATUS_SUCCESS;
}

SWITCH_MODULE_LOAD_FUNCTION(mod_mmtel_load)
{
	switch_application_interface_t *app_interface;
	switch_api_interface_t *api_interface;

	*module_interface = switch_loadable_module_create_module_interface(pool, modname);
	memset(&mm_globals, 0, sizeof(mm_globals));
	mm_globals.pool = pool;

	mm_config_init(pool);
	mm_na_index_global_init(pool);
	mm_anchor_init(pool);
	mm_ccbs_init(pool);
	{
		/* bootstrap: redis params come from the same XML; if the XML is down
		 * at boot, defaults let us still reach redis for the config fallback */
		char host[64] = "127.0.0.1", prefix[32] = "mmtel";
		int rport = 6379, rtmo = 100, rpool = 8;
		const char *env;
		if ((env = getenv("MMTEL_REDIS_HOST"))) switch_snprintf(host, sizeof(host), "%s", env);
		if ((env = getenv("MMTEL_REDIS_PORT"))) rport = atoi(env);
		if ((env = getenv("MMTEL_REDIS_TIMEOUT_MS"))) rtmo = atoi(env);
		if ((env = getenv("MMTEL_REDIS_POOL_SIZE"))) rpool = atoi(env);
		if ((env = getenv("MMTEL_REDIS_KEY_PREFIX"))) switch_snprintf(prefix, sizeof(prefix), "%s", env);
		mm_redis_ha_cfg_t ha;
		memset(&ha, 0, sizeof(ha));
		switch_xml_t bxml, bcfg;
		if ((bxml = switch_xml_open_cfg("mmtel.conf", &bcfg, NULL))) {
			switch_xml_t settings = switch_xml_child(bcfg, "settings"), param;
			if (settings) {
				for (param = switch_xml_child(settings, "param"); param; param = param->next) {
					const char *name = switch_xml_attr_soft(param, "name");
					const char *val = switch_xml_attr_soft(param, "value");
					if (!strcasecmp(name, "redis-host")) switch_snprintf(host, sizeof(host), "%s", val);
					else if (!strcasecmp(name, "redis-port")) rport = atoi(val);
					else if (!strcasecmp(name, "redis-timeout-ms")) rtmo = atoi(val);
					else if (!strcasecmp(name, "redis-pool-size")) rpool = atoi(val);
					else if (!strcasecmp(name, "redis-key-prefix")) switch_snprintf(prefix, sizeof(prefix), "%s", val);
				}
			}
			mm_config_parse_ha(bcfg, &ha);
			switch_xml_free(bxml);
		}
		mm_redis_init(pool, host, rport, rtmo, rpool, prefix, &ha);
	}
	{
		char err[256];
		if (mm_config_load_and_swap(1, err, sizeof(err)) != SWITCH_STATUS_SUCCESS) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "mmtel: config load failed: %s\n", err);
			return SWITCH_STATUS_GENERR;
		}
	}
	mm_hook_init();
	mm_sync_start(pool);

	SWITCH_ADD_APP(app_interface, "mmtel_inbound", "MMTel AS inbound call pipeline",
				   "Run the MMTel service pipeline on an ISC leg",
				   mmtel_inbound_function, "direction=orig|term", SAF_SUPPORT_NOMEDIA);
	SWITCH_ADD_API(api_interface, "mmtel", "MMTel AS API", mmtel_api_function,
				   "status|anchors|reload|na-sync|cfg-sync|flush_cache [impu]|analyze <number> [calling|called] [call-source=<cs>] [pani=<hdr>] [candidates]|mwi <impu> messages-waiting=yes|no [voice-new=N voice-old=N account=<uri>]|register <impu> contact=<uri> [expires=N gruu=<uri> q=.. call-id=.. associated=impu,impu]|unregister <impu> [contact=<uri>]|reg <impu>|stir|li|imssf|ha probe");
	switch_event_reserve_subclass(MM_IMSSF_EVENT_SUBCLASS);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HANGUP_COMPLETE, NULL, mm_charging_on_hangup, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HANGUP_COMPLETE, NULL, mm_anchor_on_hangup, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HOLD,   NULL, mm_anchor_on_hold, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_UNHOLD, NULL, mm_anchor_on_hold, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_PROGRESS,       NULL, mm_anchor_on_progress, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_PROGRESS_MEDIA, NULL, mm_anchor_on_progress, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HANGUP_COMPLETE, NULL, mm_reg_on_hangup, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_ANSWER, NULL, mm_li_on_answer, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HANGUP_COMPLETE, NULL, mm_li_on_hangup, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_ANSWER, NULL, mm_imssf_on_answer, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HANGUP_COMPLETE, NULL, mm_imssf_on_hangup, NULL);
	/* ON_RESPONSE / POST_DIAL (Task 10): these two run on FreeSWITCH's shared
	 * event thread, so the bound functions only enqueue a job for the async
	 * worker pool (mm_hook_init() already started it, above) -- see mm_hook.c. */
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_PROGRESS, NULL, mm_hook_on_progress, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CHANNEL_HANGUP_COMPLETE, NULL, mm_hook_on_hangup, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CUSTOM, "sofia::transferor", mm_transfer_on_refer, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CUSTOM, "sofia::register",   mm_reg_on_register, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CUSTOM, "sofia::unregister", mm_reg_on_register, NULL);
	switch_event_bind("mod_mmtel", SWITCH_EVENT_CUSTOM, "sofia::expire",     mm_reg_on_register, NULL);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "mmtel: module loaded\n");
	return SWITCH_STATUS_SUCCESS;
}

SWITCH_MODULE_SHUTDOWN_FUNCTION(mod_mmtel_shutdown)
{
	switch_event_unbind_callback(mm_charging_on_hangup);
	switch_event_unbind_callback(mm_anchor_on_hangup);
	switch_event_unbind_callback(mm_anchor_on_progress);
	switch_event_unbind_callback(mm_reg_on_hangup);
	switch_event_unbind_callback(mm_li_on_answer);
	switch_event_unbind_callback(mm_li_on_hangup);
	switch_event_unbind_callback(mm_imssf_on_answer);
	switch_event_unbind_callback(mm_imssf_on_hangup);
	switch_event_free_subclass(MM_IMSSF_EVENT_SUBCLASS);
	/* Unbind before mm_hook_shutdown() below stops the async worker pool: once
	 * both callbacks are unbound, the shared event thread can no longer reach
	 * mm_hook_dispatch_async(), which is what lets worker_pool_stop() memset
	 * its state without racing a concurrent enqueue. */
	switch_event_unbind_callback(mm_hook_on_progress);
	switch_event_unbind_callback(mm_hook_on_hangup);
	switch_event_unbind_callback(mm_transfer_on_refer);
	switch_event_unbind_callback(mm_reg_on_register);
	mm_charging_shutdown();   /* cancel pending quota tasks before this .so unmaps */
	mm_anchor_shutdown();
	mm_sync_stop();   /* before mm_config_shutdown(): the sync thread dereferences config generations */
	mm_hook_shutdown();
	mm_config_shutdown();
	mm_redis_shutdown();
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "mmtel: shutdown complete\n");
	return SWITCH_STATUS_SUCCESS;
}
