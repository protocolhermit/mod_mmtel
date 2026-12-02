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

#ifndef MM_CHARGING_H
#define MM_CHARGING_H
#include <switch.h>
#include "mm_config.h"

switch_status_t mm_charging_start(switch_core_session_t *session, mm_cfg_gen_t *gen);
void mm_charging_stop(switch_core_session_t *session);
void mm_charging_on_hangup(switch_event_t *event);
/* Immediate CCR-Update (party change, e.g. SRVCC) on the pinned diameter_session_id. */
void mm_charging_ccr_update(switch_core_session_t *session, const char *reason);
/* Process-global hit counter: MPS sessions exempted from an OCS-unreachable/CCR-failure deny
 * (either at CCR-I or CCR-U). Reset per process. */
void mm_charging_counts(uint32_t *mps_exempt);
/* Cancel all pending quota supervision tasks; call from module shutdown before unload. */
void mm_charging_shutdown(void);

/* AoC (TS 24.647): render the OCS Cost-Information as an advice-of-charge SIP INFO toward
 * the caller. subtype is "aoc-s"|"aoc-d"|"aoc-e". No-op if AoC not provisioned (mmtel_aoc
 * unset) or the subtype is not enabled. Logs MM_AOC. Requires a live session. */
void mm_aoc_send(switch_core_session_t *session, const char *subtype);

/* P-Charging-Vector (RFC 3455 / TS 24.229) for a leg mod_mmtel itself originates: CFU/CFB/
 * CFNR(c)/hook-forward/ENUM-forward (mm_services_route), CCBS recall (mm_ccbs), ECT retarget
 * (mm_transfer). No CSCF sits between mmtel and the new callee for that hop, so mmtel is the
 * de facto charging boundary for it: fresh icid-value (this is a new dialog, not a relayed
 * one) and orig-ioi set to this network's own domain -- never a literal "mmtel" token. */
void mm_pcv_orig_value(mm_cfg_gen_t *gen, char *out, size_t len);

#endif
