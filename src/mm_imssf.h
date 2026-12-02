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

#ifndef MM_IMSSF_H
#define MM_IMSSF_H
#include <switch.h>
#include "mm_config.h"

#define MM_IMSSF_EVENT_SUBCLASS "mmtel::imssf"

/* DP index MUST match mm_imssf_cfg_t.arm[] order in mm_config.h. */
typedef enum {
	MM_IMSSF_DP_SETUP = 0,    /* CAMEL DP2 Collected_Info analogue — call setup, pre-route */
	MM_IMSSF_DP_ANSWER,       /* DP7 O_Answer / T_Answer analogue */
	MM_IMSSF_DP_DISCONNECT,   /* DP9 O_Disconnect / T_Disconnect analogue */
	MM_IMSSF_DP_SS,           /* supplementary-service invocation (CDIV/ECT/CW/barring) */
	MM_IMSSF_DP_COUNT
} mm_imssf_dp_t;

/* mm_imssf_cfg_t.arm[] in mm_config.h is a literal int arm[4] (it can't reference this
 * enum without an include cycle). Pin the contract: adding a DP must bump arm[]'s size. */
_Static_assert(MM_IMSSF_DP_COUNT == 4, "mm_imssf_cfg_t.arm[] size must equal MM_IMSSF_DP_COUNT");

/* Fire an mmtel::imssf event for an armed DP off a live session (setup / ss).
 * Non-blocking; no-op when the feature is off, the DP is disarmed, or the
 * subscription gate fails. */
void mm_imssf_fire(switch_core_session_t *session, mm_cfg_gen_t *gen,
                   mm_imssf_dp_t dp, const char *detail);

/* CHANNEL_ANSWER / CHANNEL_HANGUP_COMPLETE binds: fire ANSWER / DISCONNECT
 * from event headers (no live session needed). Acquire config internally. */
void mm_imssf_on_answer(switch_event_t *event);
void mm_imssf_on_hangup(switch_event_t *event);

/* Debug hook for `mmtel imssf test`: build + fire one DP against the running
 * config (respecting arming + subscription gates) and print the header set. */
void mm_imssf_test(mm_cfg_gen_t *gen, const char *impu, mm_imssf_dp_t dp,
                   switch_stream_handle_t *stream);

/* Per-DP process-global fire counters (index by mm_imssf_dp_t). */
void mm_imssf_counts(uint32_t out[MM_IMSSF_DP_COUNT]);

#endif
