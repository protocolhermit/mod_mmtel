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

#include "mm_media.h"

/* ponytail: plain counters for a debug line; benign races, no lock worth taking (bumped inline
 * on each announce/RBT/PRBT arm — switch_atomic_t if the count ever needs to be exact). */
static volatile unsigned int g_ann, g_rbt, g_prbt;

const char *mm_media_mode(mm_cfg_gen_t *gen)
{
	return gen->st.media_mode;
}

static const char *announce_file(mm_cfg_gen_t *gen, const char *id)
{
	int i;
	if (zstr(id)) return NULL;
	for (i = 0; i < gen->st.announce_count; i++)
		if (!strcasecmp(gen->st.announce[i].id, id)) return gen->st.announce[i].file;
	return NULL;
}

static int file_ok(const char *p)
{
	if (zstr(p)) return 0;
	if (strstr(p, "://")) return 1;   /* tone_stream/file_string: FS resolves at play time */
	return switch_file_exists(p, NULL) == SWITCH_STATUS_SUCCESS;
}

/* PRBT media-codes come from the Sh/simservs profile and are commonly subscriber-selectable via
 * self-care portals, yet flow verbatim into the `ringback` channel var, which FS resolves through
 * its file-format handlers. Unchecked, a code like http:///shout:// is an SSRF, shell_stream:// is
 * command execution, and a bare code with '..' is a path traversal. Whitelist: only tone_stream://
 * URIs, or a bare code of safe chars (no '/' or '..') that resolves under prbt_media_dir/<code>.wav.
 * Everything else is rejected and the caller falls back to normal ringback. */
static int prbt_code_safe(const char *code)
{
	static const char *ok = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
	if (zstr(code)) return 0;
	if (strstr(code, "://")) return !strncasecmp(code, "tone_stream://", 14);
	return !strstr(code, "..") && code[strspn(code, ok)] == '\0';
}

switch_status_t mm_media_announce(switch_core_session_t *session, mm_cfg_gen_t *gen, const char *id)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *file = announce_file(gen, id);

	if (strcasecmp(mm_media_mode(gen), "local") || zstr(file)) return SWITCH_STATUS_FALSE;

	/* 183 Session Progress: early media toward the caller. Best-effort — if the leg can't be
	 * pre-answered, play_file below fails and we return FALSE so the caller still rejects. */
	if (switch_channel_pre_answer(channel) != SWITCH_STATUS_SUCCESS)
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
						  "MM_ANNOUNCE pre_answer failed id=%s\n", id);
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
					  "MM_ANNOUNCE id=%s file=%s\n", id, file);
	g_ann++;
	if (switch_ivr_play_file(session, NULL, file, NULL) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	return SWITCH_STATUS_SUCCESS;
}

void mm_media_arm_ringback(switch_core_session_t *session, mm_cfg_gen_t *gen)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *prbt = switch_channel_get_variable(channel, "mmtel_prbt");
	const char *rbt = switch_channel_get_variable(channel, "mmtel_rbt");
	char ring[512];

	if (strcasecmp(mm_media_mode(gen), "local")) return;

	if (!zstr(prbt) && !prbt_code_safe(prbt)) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
						  "MM_PRBT reject code=%s unsafe, falling back to default ringback\n", prbt);
		prbt = NULL;   /* fall through to network RBT / default */
	}

	if (!zstr(prbt)) {
		if (strstr(prbt, "://")) switch_copy_string(ring, prbt, sizeof(ring));
		else switch_snprintf(ring, sizeof(ring), "%s/%s.wav", gen->st.prbt_media_dir, prbt);
		switch_channel_set_variable(channel, "ringback", ring);
		switch_channel_set_variable(channel, "instant_ringback", "true");
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_PRBT code=%s\n", prbt);
		g_prbt++;
	} else if (switch_true(rbt) && !zstr(gen->st.ringback_tone)) {
		switch_channel_set_variable(channel, "ringback", gen->st.ringback_tone);
		switch_channel_set_variable(channel, "instant_ringback", "true");
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
						  "MM_RBT tone=%s\n", gen->st.ringback_tone);
		g_rbt++;
	}
}

void mm_media_test(mm_cfg_gen_t *gen, const char *arg, switch_stream_handle_t *stream)
{
	if (zstr(arg)) return;
	if (!strncasecmp(arg, "prbt:", 5)) {
		const char *code = arg + 5;
		char path[512];
		if (!prbt_code_safe(code)) {
			stream->write_function(stream, "media prbt code=%s -> rejected (unsafe)\n", code);
			return;
		}
		if (strstr(code, "://")) switch_copy_string(path, code, sizeof(path));
		else switch_snprintf(path, sizeof(path), "%s/%s.wav", gen->st.prbt_media_dir, code);
		stream->write_function(stream, "media prbt code=%s -> %s exists=%d\n", code, path, file_ok(path));
	} else {
		const char *f = announce_file(gen, arg);
		stream->write_function(stream, "media announce id=%s -> %s exists=%d\n",
							   arg, switch_str_nil(f), file_ok(f));
	}
}

void mm_media_status(switch_stream_handle_t *stream)
{
	stream->write_function(stream, "media: announce=%u rbt=%u prbt=%u\n", g_ann, g_rbt, g_prbt);
}
