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

#ifndef MM_ICS_H
#define MM_ICS_H
#include <switch.h>
#include "mm_config.h"
#include "mm_reg.h"

typedef enum { MM_TADS_PS, MM_TADS_CS } mm_tads_domain_t;

/* Pure: does reachability + cs-gateway config say route to CS? No I/O, no session -- a live
 * cs-gateway plus anything short of REGISTERED (UNREACHABLE or UNKNOWN) means CS. */
mm_tads_domain_t mm_ics_tads_decide(mm_reg_state_t reachability, mm_cfg_gen_t *gen);

/* Session wrapper: caller already has `reachability` (mm_services_route computes it for CFNRc
 * today), so this doesn't re-query mm_reg. Logs MM_TADS, and on a CS verdict sets
 * mmtel_tads_domain=cs / mmtel_tads_gateway=<cs-gateway> for the endpoint-selection code to
 * consume. Bumps counters either way. */
mm_tads_domain_t mm_ics_tads_apply(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                   const char *impu, mm_reg_state_t reachability);

/* I2 ingress: sofia_profile_name channel var vs configured msc-server-trunk. On match, sets
 * mmtel_i2_origination=1, logs MM_I2, bumps counter. Returns 1 if I2, else 0 (no-op, including
 * when <ics> is unconfigured). */
int mm_ics_i2_check(switch_core_session_t *session, mm_cfg_gen_t *gen, const char *impu);

/* Process-global hit counters (reset per process). Any arg may be NULL. */
void mm_ics_counts(uint32_t *tads_cs, uint32_t *tads_ps, uint32_t *i2);

#endif
