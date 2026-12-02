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

#ifndef MM_CCBS_H
#define MM_CCBS_H
#include <switch.h>
#include "mm_config.h"

/* Writes a Redis-backed pending-recall record for <callee_impu, caller_impu>, TTL ttl_s.
 * Called on a busy/no-answer failure when the caller's own profile has ccbs_active (busy)
 * or ccnr_active (no-answer). Fails open (no-op) if Redis is unreachable. */
void mm_ccbs_register(const char *caller_impu, const char *callee_impu,
                      const char *target, int ttl_s);

/* Call once at module load, before any registration can occur — the pool backs the
 * detached recall threads spawned by mm_ccbs_on_register(). */
void mm_ccbs_init(switch_memory_pool_t *pool);

/* Called from mm_reg_register() right after a live (non-removal) contact is upserted for
 * impu. Scans for pending recall records keyed to impu and spawns one background recall
 * attempt per hit; each record is single-shot (deleted once scanned, never re-armed). */
void mm_ccbs_on_register(const char *impu);

#endif
