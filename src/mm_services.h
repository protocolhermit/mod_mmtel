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

#ifndef MM_SERVICES_H
#define MM_SERVICES_H
#include <switch.h>
#include "mm_config.h"
#include "mm_profile.h"
#include "mm_analysis.h"

typedef enum { MM_SVC_ALLOW = 0, MM_SVC_REJECT_603, MM_SVC_REJECT_433 } mm_svc_verdict_t;

int mm_services_caller_anonymous(switch_channel_t *channel);
int mm_services_bar_rule_hits(mm_bar_rule_t *r, const char *peer_e164, const char *peer_category,
							  int anonymous);
mm_svc_verdict_t mm_services_check_barring(mmtel_session_profile_t *p, int term,
										   const char *peer_e164, const char *peer_category,
										   int caller_anonymous);
void mm_services_apply_oir(switch_channel_t *channel, mmtel_session_profile_t *p);

switch_status_t mm_services_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								  mmtel_session_profile_t *p, mm_analysis_result_t *callee,
								  int term);

#endif
