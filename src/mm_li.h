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

#ifndef MM_LI_H
#define MM_LI_H
#include <switch.h>
#include "mm_config.h"

typedef enum { MM_LI_NONE, MM_LI_IRI, MM_LI_IRI_CC } mm_li_scope_t;

typedef struct {
    mm_li_scope_t scope;   /* none | iri | iri+cc */
    char liid[64];         /* opaque warrant handle */
    char x2_ref[64];       /* config <endpoint> name (topology stays in config) */
    char x3_ref[64];
} mm_li_warrant_t;

/* Silent per-call warrant check. Returns scope; fills *out on a hit. Inert (no redis touched)
 * when <lawful-intercept> absent. Fail-open (returns MM_LI_NONE) on redis down. served/peer are
 * already-canonical IMPUs; peer may be NULL/"" (checked only to catch the target-as-peer case). */
mm_li_scope_t mm_li_check(mm_cfg_gen_t *gen, const char *served_impu,
                          const char *peer_impu, mm_li_warrant_t *out);

/* X2: emit one IRI record for a captured event (local sink in mode=local, seam in external). */
void mm_li_iri(mm_cfg_gen_t *gen, const char *liid, const char *event, switch_event_t *src);
/* Channel convenience: reads mmtel_li_liid off the channel, then mm_li_iri (no-op if absent). */
void mm_li_iri_ch(switch_core_session_t *session, mm_cfg_gen_t *gen, const char *event);

/* X3: fork the anchored leg's media toward the CC sink/endpoint (iri+cc only). */
switch_status_t mm_li_cc_attach(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                const mm_li_warrant_t *w);

/* Event-bus IRI emitters (bound to CHANNEL_ANSWER / CHANNEL_HANGUP_COMPLETE). */
void mm_li_on_answer(switch_event_t *event);
void mm_li_on_hangup(switch_event_t *event);

/* X1-admin store ops. impu is canonicalized internally. */
switch_status_t mm_li_warrant_add(mm_cfg_gen_t *gen, const char *impu, const char *liid,
                                  const char *scope, const char *x2, const char *x3);
switch_status_t mm_li_warrant_remove(const char *impu);
void mm_li_warrant_list(switch_stream_handle_t *stream);   /* admin-gated by the caller */
int  mm_li_warrant_count(void);                            /* bounded scan; 0 if redis down */

void mm_li_counts(uint32_t *iri, uint32_t *cc);            /* iri records emitted, cc intercepts */

#endif
