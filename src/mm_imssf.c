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

#include "mm_imssf.h"

static volatile uint32_t g_hits[MM_IMSSF_DP_COUNT] = { 0 };
static const char *dp_names[MM_IMSSF_DP_COUNT] = { "setup", "answer", "disconnect", "ss" };

void mm_imssf_counts(uint32_t out[MM_IMSSF_DP_COUNT])
{
	int i;
	for (i = 0; i < MM_IMSSF_DP_COUNT; i++) out[i] = g_hits[i];
}

/* Build + fire one mmtel::imssf event. All string args may be NULL/"".
 * subscribed = profile carries an active camel-subscription-info. */
static void imssf_emit(mm_cfg_gen_t *gen, mm_imssf_dp_t dp, int subscribed,
                       const char *served, const char *caller, const char *callee,
                       const char *category, const char *direction, const char *ro_sid,
                       const char *service_key, const char *detail, int count)
{
	mm_imssf_cfg_t *m;
	switch_event_t *event = NULL;

	if ((unsigned)dp >= MM_IMSSF_DP_COUNT) return;
	m = &gen->imssf;

	if (!m->configured || !m->enabled || !m->arm[dp]) return;          /* gate 1: arming */
	if (m->require_subscription && !subscribed) return;                /* gate 2: subscription */

	if (switch_event_create_subclass(&event, SWITCH_EVENT_CUSTOM, MM_IMSSF_EVENT_SUBCLASS)
	    != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG,
			"MM_IMSSF event create failed dp=%s — call unaffected\n", dp_names[dp]);
		return;                                                        /* best-effort: never fail the call */
	}
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-dp", dp_names[dp]);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-served-impu",  zstr(served)      ? "" : served);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-caller",       zstr(caller)      ? "" : caller);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-callee",       zstr(callee)      ? "" : callee);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-category",     zstr(category)    ? "" : category);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-direction",    zstr(direction)   ? "" : direction);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-ro-session-id",zstr(ro_sid)      ? "" : ro_sid);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-service-key",  zstr(service_key) ? "" : service_key);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "imssf-detail",       zstr(detail)      ? "" : detail);
	switch_event_add_header(event, SWITCH_STACK_BOTTOM, "imssf-timestamp",
		"%" SWITCH_TIME_T_FMT, switch_epoch_time_now(NULL));

	if (switch_event_fire(&event) == SWITCH_STATUS_SUCCESS) {
		if (count) g_hits[dp]++;   /* debug `imssf test` path fires + logs but must not perturb operator counters */
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
			"MM_IMSSF dp=%s served=%s ro-session-id=%s detail=%s\n",
			dp_names[dp], zstr(served) ? "-" : served, zstr(ro_sid) ? "-" : ro_sid,
			zstr(detail) ? "-" : detail);
	} else {
		switch_event_destroy(&event);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG,
			"MM_IMSSF event fire failed dp=%s — call unaffected\n", dp_names[dp]);
	}
}

void mm_imssf_fire(switch_core_session_t *session, mm_cfg_gen_t *gen,
                   mm_imssf_dp_t dp, const char *detail)
{
	switch_channel_t *ch = switch_core_session_get_channel(session);
	int subscribed = switch_true(switch_channel_get_variable(ch, "mmtel_camel_active"));
	imssf_emit(gen, dp, subscribed,
		switch_channel_get_variable(ch, "mmtel_served_impu"),
		switch_channel_get_variable(ch, "mmtel_caller_e164"),
		switch_channel_get_variable(ch, "mmtel_callee_e164"),
		switch_channel_get_variable(ch, "mmtel_call_category"),
		switch_channel_get_variable(ch, "mmtel_direction"),
		switch_channel_get_variable(ch, "diameter_session_id"),
		switch_channel_get_variable(ch, "mmtel_camel_service_key"),
		detail, 1);
}

static void imssf_from_event(switch_event_t *event, mm_imssf_dp_t dp, const char *detail)
{
	mm_cfg_gen_t *gen;
	int subscribed;
	/* Only warranted-shaped mmtel calls carry a served-impu; skip anything else cheaply. */
	if (zstr(switch_event_get_header(event, "variable_mmtel_served_impu"))) return;
	if (!(gen = mm_config_acquire())) return;
	subscribed = switch_true(switch_event_get_header(event, "variable_mmtel_camel_active"));
	imssf_emit(gen, dp, subscribed,
		switch_event_get_header(event, "variable_mmtel_served_impu"),
		switch_event_get_header(event, "variable_mmtel_caller_e164"),
		switch_event_get_header(event, "variable_mmtel_callee_e164"),
		switch_event_get_header(event, "variable_mmtel_call_category"),
		switch_event_get_header(event, "variable_mmtel_direction"),
		switch_event_get_header(event, "variable_diameter_session_id"),
		switch_event_get_header(event, "variable_mmtel_camel_service_key"),
		detail, 1);
	mm_config_release(gen);
}

void mm_imssf_on_answer(switch_event_t *event) { imssf_from_event(event, MM_IMSSF_DP_ANSWER, "answer"); }
void mm_imssf_on_hangup(switch_event_t *event) { imssf_from_event(event, MM_IMSSF_DP_DISCONNECT, "hangup"); }

void mm_imssf_test(mm_cfg_gen_t *gen, const char *impu, mm_imssf_dp_t dp,
                   switch_stream_handle_t *stream)
{
	mm_imssf_cfg_t *m = &gen->imssf;
	if (!m->configured) { stream->write_function(stream, "-ERR im-ssf not configured\n"); return; }
	stream->write_function(stream,
		"dp=%s enabled=%d armed=%d require-subscription=%d served=%s -> %s\n",
		dp_names[dp], m->enabled, m->arm[dp], m->require_subscription,
		zstr(impu) ? "-" : impu,
		(m->enabled && m->arm[dp]) ? (m->require_subscription ? "would-fire (subscription bypassed for test)" : "would-fire") : "no-op");
	/* Fire against the running config: served impu goes through, other fields empty
	 * (no live call). Honours the arming gate; subscription treated as satisfied so the
	 * operator can prove header population without provisioning a subscriber. */
	imssf_emit(gen, dp, 1, impu, "", "", "", "", "", "", "test", 0);   /* count=0: don't bump operator counters */
}
