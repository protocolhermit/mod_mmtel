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

#ifndef MM_ROAM_H
#define MM_ROAM_H
#include <switch.h>
#include "mm_config.h"
#include "mm_profile.h"

typedef enum { MM_ROAM_HOME, MM_ROAM_LBO, MM_ROAM_TRF } mm_roam_policy_t;

typedef struct {
	mm_roam_policy_t policy;
	char vplmn[64];        /* the P-Visited-Network-ID value, "" if absent */
	char route[256];       /* egress breakout route for lbo/trf, "" for home */
	int  needs_anchor;     /* TRF media-path control -> SP3 full-media anchor */
} mm_roam_result_t;

/* Pure classifier: vplmn = P-Visited-Network-ID value (may be NULL/empty);
 * suppressed = 1 when the served user's <roaming-allowed> is inactive -> forces home. */
mm_roam_policy_t mm_roam_classify_raw(mm_cfg_gen_t *gen, const char *vplmn,
                                      int suppressed, mm_roam_result_t *out);

/* Session classifier: pulls the VPLMN from the channel (mmtel_vplmn override ->
 * sip_h_P-Visited-Network-Id -> sip_P-Visited-Network-Id), applies profile suppression,
 * sets mmtel_roaming / mmtel_roam_route / mmtel_roam_policy + the MM_ROAM marker. */
switch_status_t mm_roam_classify(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                 const mmtel_session_profile_t *profile, mm_roam_result_t *out);

/* Process-global hit counters (reset per process). */
void mm_roam_counts(uint32_t *lbo, uint32_t *trf, uint32_t *home);

#endif
