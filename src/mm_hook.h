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

#ifndef MM_HOOK_H
#define MM_HOOK_H
#include <switch.h>
#include "mm_hook_plan.h"
#include "mm_config.h"
#include "mm_profile.h"

/* What the pipeline should do after mm_hook_apply(). */
typedef enum {
	MM_HOOK_TERM_CONTINUE = 0,  /* proceed with the pipeline */
	MM_HOOK_TERM_STOP           /* channel hung up or redirected; return now */
} mm_hook_term_t;

/* Driver abstraction. A "grpc" slot is reserved and documented but
 * unimplemented -- adding it touches only this file, the same way SP8 kept
 * the x5u-fetch seam open behind mm_stir.c. */
typedef struct {
	const char *name;
	switch_status_t (*post)(const mm_hook_point_cfg_t *cfg, const char *req_json,
	                        char *resp, size_t cap);
} mm_hook_driver_t;

const mm_hook_driver_t *mm_hook_driver_for(const char *name);
switch_status_t mm_hook_http_post(const mm_hook_point_cfg_t *cfg,
                                  const char *req_json, char *resp, size_t cap);

switch_status_t mm_hook_init(void);
void            mm_hook_shutdown(void);

/* Synchronous invoke. Returns SWITCH_STATUS_SUCCESS with a validated plan in
 * out, or SWITCH_STATUS_FALSE meaning "no plan" -- in which case the fail
 * policy has already been applied to the channel, so the caller must check
 * whether the channel is still up before continuing. */
switch_status_t mm_hook_invoke(switch_core_session_t *session, mm_cfg_gen_t *gen,
                               mm_hook_point_t point, const char *raw_xml,
                               mm_hook_plan_t *out);

/* Executes a validated plan against the channel, masking actions that are
 * not legal at this point. */
mm_hook_term_t  mm_hook_apply(switch_core_session_t *session, mm_hook_point_t point,
                              const mm_hook_plan_t *plan);

/* Convenience: invoke + apply. The form every pipeline call site uses. */
mm_hook_term_t  mm_hook_run(switch_core_session_t *session, mm_cfg_gen_t *gen,
                            mm_hook_point_t point, const char *raw_xml);

/* Async dispatch for the event-bound points; never blocks the caller. */
void            mm_hook_dispatch_async(const char *session_uuid, mm_hook_point_t point);

/* Event callbacks for ON_RESPONSE (CHANNEL_PROGRESS) and POST_DIAL
 * (CHANNEL_HANGUP_COMPLETE). Bound in mod_mmtel.c. Both run on FreeSWITCH's
 * shared event thread and must do nothing but enqueue via
 * mm_hook_dispatch_async() -- see mm_hook.c for the load-bearing comment. */
void            mm_hook_on_progress(switch_event_t *event);
void            mm_hook_on_hangup(switch_event_t *event);

/* MODIFY_SDP: starts a media tap on the (already anchored) leg, writing to
 * <media-sink-dir>/<token>-<uuid>.wav. Generalises mm_li_cc_attach()'s X3
 * pattern. Never fails the call -- an unconfigured sink or a failed recorder
 * logs the gap and returns SWITCH_STATUS_FALSE. */
switch_status_t mm_hook_media_tap_attach(switch_core_session_t *session,
                                         mm_cfg_gen_t *gen, const char *token);

/* Observability (Task 11). */
void            mm_hook_status(switch_stream_handle_t *stream, mm_cfg_gen_t *gen);

#endif
