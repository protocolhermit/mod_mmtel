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

#include "mm_ics.h"

static volatile uint32_t g_tads_cs = 0, g_tads_ps = 0, g_i2 = 0;

void mm_ics_counts(uint32_t *tads_cs, uint32_t *tads_ps, uint32_t *i2)
{
	if (tads_cs) *tads_cs = g_tads_cs;
	if (tads_ps) *tads_ps = g_tads_ps;
	if (i2)      *i2      = g_i2;
}

mm_tads_domain_t mm_ics_tads_decide(mm_reg_state_t reachability, mm_cfg_gen_t *gen)
{
	if (zstr(gen->st.cs_gateway) || reachability == MM_REG_REGISTERED) return MM_TADS_PS;
	return MM_TADS_CS;
}

static const char *tads_reach_str(mm_reg_state_t r)
{
	return r == MM_REG_REGISTERED ? "reachable" : r == MM_REG_UNREACHABLE ? "unreachable" : "unknown";
}

mm_tads_domain_t mm_ics_tads_apply(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                   const char *impu, mm_reg_state_t reachability)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	mm_tads_domain_t domain = mm_ics_tads_decide(reachability, gen);

	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
	                  "MM_TADS impu=%s domain=%s reason=%s\n",
	                  switch_str_nil(impu), domain == MM_TADS_CS ? "cs" : "ps",
	                  tads_reach_str(reachability));
	if (domain == MM_TADS_CS) {
		switch_channel_set_variable(channel, "mmtel_tads_domain", "cs");
		switch_channel_set_variable(channel, "mmtel_tads_gateway", gen->st.cs_gateway);
		g_tads_cs++;
	} else {
		g_tads_ps++;
	}
	return domain;
}

int mm_ics_i2_check(switch_core_session_t *session, mm_cfg_gen_t *gen, const char *impu)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *profile = switch_channel_get_variable(channel, "sofia_profile_name");

	if (zstr(gen->ics.msc_server_trunk) || zstr(profile) ||
	    strcasecmp(profile, gen->ics.msc_server_trunk)) return 0;

	switch_channel_set_variable(channel, "mmtel_i2_origination", "1");
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
	                  "MM_I2 impu=%s trunk=%s\n", switch_str_nil(impu), gen->ics.msc_server_trunk);
	g_i2++;
	return 1;
}
