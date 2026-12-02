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

#include "mm_hook_json.h"
#include <switch_json.h>

/* Copies the comma-separated allowlist one name at a time, reading each from
 * the channel. Absent headers are omitted rather than sent empty, so a handler
 * can distinguish "not present" from "present and blank". */
static void add_headers(cJSON *dst, switch_channel_t *ch, const char *allowlist)
{
	char list[512], *p, *save = NULL;
	switch_copy_string(list, allowlist ? allowlist : "", sizeof(list));
	for (p = strtok_r(list, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
		char var[160];
		const char *v;
		while (*p == ' ') p++;
		if (!*p) continue;
		switch_snprintf(var, sizeof(var), "sip_h_%s", p);
		v = switch_channel_get_variable(ch, var);
		if (zstr(v)) {
			/* sofia exposes a few well-known headers unprefixed */
			v = switch_channel_get_variable(ch, p);
		}
		if (!zstr(v)) cJSON_AddStringToObject(dst, p, v);
	}
}

static void add_var(cJSON *dst, switch_channel_t *ch, const char *name)
{
	const char *v = switch_channel_get_variable(ch, name);
	if (!zstr(v)) cJSON_AddStringToObject(dst, name, v);
}

/* Like add_var(), but the JSON key differs from the channel-var name --
 * used for the four fixed call_context fields, whose wire keys drop the
 * "mmtel_" prefix per the spec. */
static void add_var_as(cJSON *dst, switch_channel_t *ch, const char *json_key,
                       const char *chan_var)
{
	const char *v = switch_channel_get_variable(ch, chan_var);
	if (!zstr(v)) cJSON_AddStringToObject(dst, json_key, v);
}

char *mm_hook_json_build_request(switch_core_session_t *session,
                                 mm_hook_point_t point,
                                 const mm_hook_point_cfg_t *cfg,
                                 const char *node_id,
                                 const char *raw_xml,
                                 int response_code,
                                 const char *response_reason)
{
	switch_channel_t *ch = switch_core_session_get_channel(session);
	cJSON *root = cJSON_CreateObject();
	cJSON *ctx  = cJSON_CreateObject();
	cJSON *hdrs = cJSON_CreateObject();
	cJSON *vars = cJSON_CreateObject();
	const char *v;
	char *out;

	if (!root || !ctx || !hdrs || !vars) {
		if (root) cJSON_Delete(root);
		if (ctx)  cJSON_Delete(ctx);
		if (hdrs) cJSON_Delete(hdrs);
		if (vars) cJSON_Delete(vars);
		return NULL;
	}

	cJSON_AddStringToObject(root, "hook_point", mm_hook_point_name(point));
	cJSON_AddNumberToObject(root, "hook_version", 1);

	cJSON_AddStringToObject(ctx, "session_uuid", switch_core_session_get_uuid(session));
	v = switch_channel_get_variable(ch, "mmtel_direction");
	cJSON_AddStringToObject(ctx, "direction", zstr(v) ? "" : v);
	v = switch_channel_get_variable(ch, "sip_method");
	cJSON_AddStringToObject(ctx, "sip_method", zstr(v) ? "INVITE" : v);
	cJSON_AddStringToObject(ctx, "dialog_state",
		switch_channel_test_flag(ch, CF_ANSWERED) ? "confirmed" : "early");

	add_var_as(ctx, ch, "served_impu",   "mmtel_served_impu");
	add_var_as(ctx, ch, "caller_e164",   "mmtel_caller_e164");
	add_var_as(ctx, ch, "callee_e164",   "mmtel_callee_e164");
	add_var_as(ctx, ch, "call_category", "mmtel_call_category");
	cJSON_AddStringToObject(ctx, "node_id", zstr(node_id) ? "" : node_id);
	cJSON_AddNumberToObject(ctx, "timestamp_ms",
		(double)(switch_time_now() / 1000));

	if (point == MM_HOOK_ON_RESPONSE && response_code) {
		cJSON_AddNumberToObject(ctx, "response_code", response_code);
		cJSON_AddStringToObject(ctx, "response_reason",
			zstr(response_reason) ? "" : response_reason);
	}

	add_headers(hdrs, ch, cfg->header_allowlist);
	cJSON_AddItemToObject(ctx, "headers", hdrs);

	add_var(vars, ch, "mmtel_dn_set");
	add_var(vars, ch, "mmtel_verstat");
	add_var(vars, ch, "mmtel_user_location");
	cJSON_AddItemToObject(ctx, "channel_vars", vars);

	cJSON_AddItemToObject(root, "call_context", ctx);

	if (!zstr(raw_xml)) {
		cJSON *ud = cJSON_CreateObject();
		if (ud) {
			cJSON_AddStringToObject(ud, "vendor", cfg->vendor);
			cJSON_AddStringToObject(ud, "raw_xml", raw_xml);
			cJSON_AddItemToObject(root, "user_data", ud);
		}
	}

	out = cJSON_PrintUnformatted(root);
	cJSON_Delete(root);
	return out;
}

static void str_field(cJSON *o, const char *k, char *dst, size_t dlen)
{
	cJSON *i = cJSON_GetObjectItem(o, k);
	*dst = '\0';
	if (i && i->type == cJSON_String && i->valuestring)
		switch_copy_string(dst, i->valuestring, dlen);
}

mm_hook_err_t mm_hook_json_parse_plan(const char *body, mm_hook_plan_t *out)
{
	cJSON *root, *acts, *it;
	mm_hook_err_t rc;

	memset(out, 0, sizeof(*out));
	if (zstr(body)) return MM_HOOK_ERR_MISSING_FIELD;

	root = cJSON_Parse(body);
	if (!root) return MM_HOOK_ERR_UNKNOWN_TYPE;

	acts = cJSON_GetObjectItem(root, "actions");
	if (!acts || acts->type != cJSON_Array) {
		cJSON_Delete(root);
		return MM_HOOK_ERR_MISSING_FIELD;
	}

	for (it = acts->child; it; it = it->next) {
		mm_hook_action_t *a;
		cJSON *code;

		if (out->n >= MM_HOOK_MAX_ACTIONS) {
			cJSON_Delete(root);
			return MM_HOOK_ERR_TOO_MANY;
		}
		a = &out->a[out->n];
		memset(a, 0, sizeof(*a));

		{	char t[64];
			str_field(it, "type", t, sizeof(t));
			a->type = mm_hook_act_from_str(t); }

		/* "name" doubles as the header name and the channel-var key; the
		 * wire uses "key" for variables, so accept either. */
		str_field(it, "name", a->name, sizeof(a->name));
		if (!*a->name) str_field(it, "key", a->name, sizeof(a->name));
		/* ADD_BODY_PART carries the content type in the proto's field name. */
		if (!*a->name) str_field(it, "content_type", a->name, sizeof(a->name));
		str_field(it, "value",   a->value,   sizeof(a->value));
		if (!*a->value) str_field(it, "reason", a->value, sizeof(a->value));
		/* ADD_BODY_PART's payload, likewise. */
		if (!*a->value) str_field(it, "body", a->value, sizeof(a->value));
		str_field(it, "regex",   a->regex,   sizeof(a->regex));
		str_field(it, "replace", a->replace, sizeof(a->replace));
		str_field(it, "target",  a->target,  sizeof(a->target));
		if (!*a->target) str_field(it, "media", a->target, sizeof(a->target));
		/* MODIFY_SDP's sink token rides in the proto's `body` field. Gated on
		 * the type: ungated, ADD_BODY_PART's payload would land in `target`
		 * too, since both fields are still empty here. */
		if (a->type == MM_HOOK_ACT_MODIFY_SDP && !*a->target)
			str_field(it, "body", a->target, sizeof(a->target));

		code = cJSON_GetObjectItem(it, "code");
		if (code && code->type == cJSON_Number) a->code = code->valueint;

		out->n++;
	}
	cJSON_Delete(root);

	rc = mm_hook_plan_validate(out);
	if (rc != MM_HOOK_OK) out->n = 0;   /* validate-then-execute: apply nothing */
	return rc;
}
