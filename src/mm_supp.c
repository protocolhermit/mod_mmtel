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

#include "mm_supp.h"
#include "mm_charging.h"
#include "mm_media.h"
#include "mm_reg.h"

int mm_supp_is_conf(mm_cfg_gen_t *gen, const char *req_uri)
{
	switch_regex_t *re = NULL;
	int ovec[6], n;
	if (zstr(gen->st.conf_factory_match) || zstr(req_uri)) return 0;
	n = switch_regex_perform(req_uri, gen->st.conf_factory_match, &re, ovec, 6);
	switch_regex_safe_free(re);
	return n > 0;
}

switch_status_t mm_supp_conf_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								   const char *callee_raw)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	char room[160], app[224], user[96];
	const char *p, *at;

	if (switch_true(switch_channel_get_variable(channel, "mmtel_i2_origination"))) {
		/* CONF needs FS to own real RTP (mod_conference mixing); an I2 leg is signaling-only
		 * (TS 23.292 §6.3) and has no local media to anchor — there is no workaround short of
		 * anchoring, which defeats the point of I2 staying media-free. */
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
						  "MM_CONF reject reason=i2-no-media\n");
		switch_channel_hangup(channel, SWITCH_CAUSE_FACILITY_NOT_IMPLEMENTED);
		return SWITCH_STATUS_FALSE;
	}

	/* Room named by the factory URI user-part: all callers to the same factory URI land in
	 * one ad-hoc room. ponytail: real CONF (TS 24.605) allocates a unique conference per
	 * factory invocation and hands its URI back — that needs dialog state; the interim local
	 * mode names the room by the factory user-part, which is enough to mix ad-hoc callers. */
	p = callee_raw;
	if (!strncasecmp(p, "sip:", 4)) p += 4;
	at = strchr(p, '@');
	switch_snprintf(user, sizeof(user), "%.*s", at ? (int)(at - p) : (int)strlen(p), p);
	/* Sanitize the factory user-part before it reaches the conference app arg: a loose
	 * factory-uri-match plus a crafted URI could otherwise inject app-arg separators
	 * (@, whitespace) and mis-target the room/profile. Keep only [A-Za-z0-9._-]. */
	{
		char *q;
		for (q = user; *q; q++) {
			char c = *q;
			if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
				  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
				*q = '_';
		}
	}
	switch_snprintf(room, sizeof(room), "%s%s", gen->st.conf_room_prefix, user);

	switch_channel_set_variable(channel, "bypass_media", "false");   /* CONF anchors media */
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					  "MM_CONF room=%s user=%s mode=%s\n", room, user, mm_media_mode(gen));

	if (strcasecmp(mm_media_mode(gen), "local")) {
		/* mode=mrfp: external MRFP routing lands here in the MRFP sub-project */
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
						  "MM_CONF mode=mrfp not available yet\n");
		switch_channel_hangup(channel, SWITCH_CAUSE_FACILITY_NOT_IMPLEMENTED);
		return SWITCH_STATUS_FALSE;
	}

	/* Charge the conference leg like a normal call leg: CCR-Initial on join (reject on OCS
	 * denial), CCR-Terminate on leave via the CHANNEL_HANGUP_COMPLETE handler. */
	if (mm_charging_start(session, gen) != SWITCH_STATUS_SUCCESS) {
		switch_channel_hangup(channel, SWITCH_CAUSE_CALL_REJECTED);
		return SWITCH_STATUS_FALSE;
	}

	switch_snprintf(app, sizeof(app), "%s@default", room);
	switch_core_session_execute_application(session, "conference", app);
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_supp_mwi(const char *impu, const char *waiting, const char *vnew,
							const char *vold, const char *account)
{
	switch_event_t *event;
	int on = waiting && switch_true(waiting);

	if (zstr(impu)) return SWITCH_STATUS_FALSE;

	mm_reg_contact_t ct[MM_REG_MAX_CONTACTS];
	int nct = mm_reg_lookup(impu, ct, MM_REG_MAX_CONTACTS);
	const char *target = nct > 0 ? (!zstr(ct[0].gruu) ? ct[0].gruu : ct[0].contact) : impu;

	if (switch_event_create(&event, SWITCH_EVENT_MESSAGE_WAITING) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "MWI-Messages-Waiting", on ? "yes" : "no");
	switch_event_add_header(event, SWITCH_STACK_BOTTOM, "MWI-Voice-Message", "%s/%s (0/0)",
							zstr(vnew) ? "0" : vnew, zstr(vold) ? "0" : vold);
	switch_event_add_header_string(event, SWITCH_STACK_BOTTOM, "MWI-Message-Account",
								   zstr(account) ? target : account);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
					  "MM_MWI impu=%s waiting=%s new=%s old=%s target=%s\n", impu, on ? "yes" : "no",
					  zstr(vnew) ? "0" : vnew, zstr(vold) ? "0" : vold, target);
	switch_event_fire(&event);
	return SWITCH_STATUS_SUCCESS;
}
