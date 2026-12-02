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

#include "mm_roam.h"

static volatile uint32_t g_lbo = 0, g_trf = 0, g_home = 0;
void mm_roam_counts(uint32_t *lbo, uint32_t *trf, uint32_t *home)
{
	if (lbo)  *lbo  = g_lbo;
	if (trf)  *trf  = g_trf;
	if (home) *home = g_home;
}

mm_roam_policy_t mm_roam_classify_raw(mm_cfg_gen_t *gen, const char *vplmn,
                                      int suppressed, mm_roam_result_t *out)
{
	mm_roam_cfg_t *r = &gen->roam;
	mm_roam_entry_t *hit = NULL;
	const char *pol;
	int i;

	memset(out, 0, sizeof(*out));
	if (!zstr(vplmn)) switch_copy_string(out->vplmn, vplmn, sizeof(out->vplmn));

	if (!r->configured) { out->policy = MM_ROAM_HOME; return out->policy; }

	pol = r->default_policy;
	if (!zstr(vplmn)) {
		for (i = 0; i < r->entry_count; i++) {
			if (!strcmp(r->entries[i].match, "*") || !strcasecmp(r->entries[i].match, vplmn)) {
				hit = &r->entries[i];
				break;
			}
		}
	}
	if (hit) pol = hit->policy;
	if (suppressed) pol = "home";   /* subscriber not roaming-enabled -> never optimise */

	if (!strcasecmp(pol, "lbo"))      out->policy = MM_ROAM_LBO;
	else if (!strcasecmp(pol, "trf")) out->policy = MM_ROAM_TRF;
	else                              out->policy = MM_ROAM_HOME;

	if (out->policy != MM_ROAM_HOME && hit && !suppressed) {
		switch_copy_string(out->route, hit->route, sizeof(out->route));
		out->needs_anchor = hit->anchor;
	}
	return out->policy;
}

static const char *roam_policy_str(mm_roam_policy_t p)
{
	return p == MM_ROAM_LBO ? "lbo" : p == MM_ROAM_TRF ? "trf" : "home";
}

switch_status_t mm_roam_classify(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                 const mmtel_session_profile_t *profile, mm_roam_result_t *out)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *vplmn;
	int suppressed = profile ? profile->roaming_suppressed : 0;
	const char *ps;

	/* Inert when unconfigured: no <roaming> block -> no var reads, no counter, no channel var,
	 * no MM_ROAM marker (byte-identical to SP1-8 for non-roaming deployments). out is still
	 * zeroed with policy=HOME so the caller's anchor-OR reads needs_anchor=0. Mirrors mm_emerg,
	 * which is silent on ordinary calls. */
	if (!gen->roam.configured) {
		memset(out, 0, sizeof(*out));
		out->policy = MM_ROAM_HOME;
		return SWITCH_STATUS_SUCCESS;
	}

	vplmn = switch_channel_get_variable(channel, "mmtel_vplmn");
	if (zstr(vplmn)) vplmn = switch_channel_get_variable(channel, "sip_h_P-Visited-Network-Id");
	if (zstr(vplmn)) vplmn = switch_channel_get_variable(channel, "sip_P-Visited-Network-Id");

	/* external mode is a documented seam stub: it logs and falls through to the local table. */
	if (!strcasecmp(gen->roam.mode, "external") && gen->roam.configured)
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			"MM_ROAM mode=external not-configured\n");

	mm_roam_classify_raw(gen, vplmn, suppressed, out);
	ps = roam_policy_str(out->policy);

	if (out->policy == MM_ROAM_LBO) g_lbo++;
	else if (out->policy == MM_ROAM_TRF) g_trf++;
	else g_home++;

	if (out->policy != MM_ROAM_HOME) {
		char v[128];
		switch_snprintf(v, sizeof(v), "%s.%s", out->vplmn, ps);
		switch_channel_set_variable(channel, "mmtel_roaming", v);
		if (!zstr(out->route)) switch_channel_set_variable(channel, "mmtel_roam_route", out->route);
	}
	switch_channel_set_variable(channel, "mmtel_roam_policy", ps);

	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
		"MM_ROAM vplmn=%s policy=%s route=%s anchor=%d\n",
		zstr(out->vplmn) ? "-" : out->vplmn, ps,
		zstr(out->route) ? "-" : out->route, out->needs_anchor);
	return SWITCH_STATUS_SUCCESS;
}
