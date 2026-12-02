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

#ifndef MM_EMERG_H
#define MM_EMERG_H
#include <switch.h>
#include "mm_config.h"

typedef enum { MM_EMERG_NONE, MM_EMERG_EMERGENCY, MM_EMERG_MPS } mm_emerg_class_t;

typedef struct {
	mm_emerg_class_t cls;
	int  priority;        /* MPS: parsed level; emergency: fixed high sentinel */
	char ns[16];          /* MPS namespace (wps/ets/q735); "" for emergency */
	char subtype[16];     /* emergency sub-type (sos, sos.ecall, …); "" for MPS */
} mm_emerg_result_t;

#define MM_EMERG_PRIO_MAX 100   /* emergency ranks above any MPS level */

/* Pure classifier: no session needed. req_uri = full Request-URI (may hold a service URN);
 * dialled = normalized dialled digits (E.164 or raw); rp = Resource-Priority header value or NULL;
 * marker = the upstream-marker channel-var value or NULL. Fills out; returns out->cls. */
mm_emerg_class_t mm_emerg_classify_raw(mm_cfg_gen_t *gen, const char *req_uri,
                                       const char *dialled, const char *rp,
                                       const char *marker, mm_emerg_result_t *out);

/* Session classifier: pulls req-uri / dialled / Resource-Priority / marker from the channel,
 * fills out, and sets mmtel_emergency / mmtel_mps / mmtel_priority channel vars + MM_EMERG/MM_MPS
 * markers. callee_raw is the raw callee string already resolved by mmtel_inbound. */
switch_status_t mm_emerg_classify(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                  const char *callee_raw, mm_emerg_result_t *out);

/* Process-global hit counters (reset per process). */
void mm_emerg_counts(uint32_t *emergency, uint32_t *mps);

#endif
