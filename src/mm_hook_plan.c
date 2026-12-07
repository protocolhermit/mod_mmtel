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

#include "mm_hook_plan.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *ACT_NAMES[MM_HOOK_ACT_MAX] = {
	"NONE",
	"ADD_HEADER", "MODIFY_HEADER", "REMOVE_HEADER",
	"SET_VARIABLE", "EXPORT_VARIABLE",
	"ADD_BODY_PART", "MODIFY_SDP",
	"CONTINUE", "DROP", "REJECT",
	"FORWARD", "REDIRECT", "PLAY_MEDIA_THEN_CONTINUE"
};

static const char *POINT_NAMES[MM_HOOK_POINT_MAX] = {
	"ON_INVITE", "PRE_ROUTING", "PRE_ANSWER", "ON_RESPONSE", "POST_DIAL"
};

const char *mm_hook_act_name(mm_hook_act_t a)
{
	if (a < 0 || a >= MM_HOOK_ACT_MAX) return "NONE";
	return ACT_NAMES[a];
}

mm_hook_act_t mm_hook_act_from_str(const char *s)
{
	int i;
	if (!s || !*s) return MM_HOOK_ACT_NONE;
	for (i = 1; i < MM_HOOK_ACT_MAX; i++)
		if (!strcmp(s, ACT_NAMES[i])) return (mm_hook_act_t)i;
	return MM_HOOK_ACT_NONE;
}

const char *mm_hook_point_name(mm_hook_point_t p)
{
	if (p < 0 || p >= MM_HOOK_POINT_MAX) return "UNKNOWN";
	return POINT_NAMES[p];
}

mm_hook_point_t mm_hook_point_from_str(const char *s)
{
	int i;
	if (!s || !*s) return MM_HOOK_POINT_MAX;
	for (i = 0; i < MM_HOOK_POINT_MAX; i++)
		if (!strcmp(s, POINT_NAMES[i])) return (mm_hook_point_t)i;
	return MM_HOOK_POINT_MAX;
}

int mm_hook_act_is_terminal(mm_hook_act_t a)
{
	return a >= MM_HOOK_ACT_CONTINUE && a <= MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE;
}

/* Spec 3.1. Rows are hook points, columns are action classes. Kept as an
 * explicit switch rather than a bitmask table so the rules read as prose --
 * this is a correctness surface a reviewer needs to check against the spec,
 * not code to be clever in. */
int mm_hook_act_legal_at(mm_hook_act_t a, mm_hook_point_t p)
{
	if (p < 0 || p >= MM_HOOK_POINT_MAX) return 0;

	switch (a) {
	case MM_HOOK_ACT_ADD_HEADER:
	case MM_HOOK_ACT_MODIFY_HEADER:
	case MM_HOOK_ACT_REMOVE_HEADER:
		/* POST_DIAL is after teardown: there is no message left to stamp. */
		return p != MM_HOOK_POST_DIAL;

	case MM_HOOK_ACT_SET_VARIABLE:
	case MM_HOOK_ACT_EXPORT_VARIABLE:
		return 1;                                  /* legal everywhere */

	case MM_HOOK_ACT_CONTINUE:
	case MM_HOOK_ACT_REJECT:
	case MM_HOOK_ACT_FORWARD:
	case MM_HOOK_ACT_REDIRECT:
	case MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE:
		/* Only the three synchronous points can still steer the call. */
		return p == MM_HOOK_ON_INVITE || p == MM_HOOK_PRE_ROUTING ||
		       p == MM_HOOK_PRE_ANSWER;

	case MM_HOOK_ACT_DROP:
		/* Also legal at ON_RESPONSE, where it means "hang up now" rather
		 * than "suppress the response" -- the response has already gone. */
		return p != MM_HOOK_POST_DIAL;

	case MM_HOOK_ACT_ADD_BODY_PART:
		/* FreeSWITCH supports multipart on the outbound INVITE only, never on
		 * a response -- the three synchronous points all precede that INVITE
		 * being built, so all three are legal. */
		return p == MM_HOOK_ON_INVITE || p == MM_HOOK_PRE_ROUTING ||
		       p == MM_HOOK_PRE_ANSWER;

	case MM_HOOK_ACT_MODIFY_SDP:
		/* Narrower than ADD_BODY_PART: the anchor decision this action
		 * depends on is taken once, in mod_mmtel.c's PRE_ROUTING-adjacent
		 * block. PRE_ANSWER's hook dispatch runs after that window has
		 * already closed, so a MODIFY_SDP fired only at PRE_ANSWER would
		 * validate, log "requested", and silently never start the tap --
		 * excluded here so that request is rejected instead of silently
		 * dropped. */
		return p == MM_HOOK_ON_INVITE || p == MM_HOOK_PRE_ROUTING;

	default:
		return 0;
	}
}

/* RFC 3261 token: alphanum / "-" / "." / "!" / "%" / "*" / "_" / "+" / "`"
 * / "'" / "~". Notably excludes SP and ":", which is what stops a name from
 * terminating the header and starting another. */
int mm_hook_header_name_ok(const char *n)
{
	const unsigned char *p = (const unsigned char *)n;
	if (!n || !*n) return 0;
	for (; *p; p++) {
		if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		    (*p >= '0' && *p <= '9')) continue;
		if (strchr("-.!%*_+`'~", (char)*p)) continue;
		return 0;
	}
	return 1;
}

int mm_hook_value_ok(const char *v)
{
	if (!v) return 0;
	return !strchr(v, '\r') && !strchr(v, '\n');
}

int mm_hook_var_key_ok(const char *k)
{
	if (!k || !*k) return 0;
	if (!strncmp(k, "mmtel_hook_", 11)) return 1;   /* carve-out */
	if (!strncmp(k, "mmtel_", 6)) return 0;         /* pipeline-owned */
	return mm_hook_value_ok(k) && !strchr(k, '=');
}

int mm_hook_content_type_ok(const char *s)
{
	const unsigned char *p = (const unsigned char *)s;
	int slashes = 0, before = 0, after = 0;

	if (!s || !*s) return 0;
	for (; *p; p++) {
		if (*p == '/') {
			if (++slashes > 1) return 0;
			continue;
		}
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		      (*p >= '0' && *p <= '9') ||
		      *p == '-' || *p == '.' || *p == '+'))
			return 0;
		if (slashes) after++; else before++;
	}
	return slashes == 1 && before > 0 && after > 0;
}

int mm_hook_media_tap_token_ok(const char *s)
{
	const unsigned char *p = (const unsigned char *)s;
	size_t n = 0;

	if (!s || !*s) return 0;
	for (; *p; p++, n++) {
		if (n >= 64) return 0;
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
		      (*p >= '0' && *p <= '9') || *p == '-' || *p == '_'))
			return 0;
	}
	return 1;
}

/* FORWARD's target reaches mm_services_route() as a raw fragment of the gateway
 * dial-string it builds (scheme optional -- mm_services.c strips sip:/sips:/tel:
 * if present, else dials the value as-is, same as a CDIV target). Denies the
 * characters that would let it break out of that fragment: ',' starts another
 * dial-string leg, '{'/'}' open or close a leg's channel-var block, the rest are
 * quoting/redirection metacharacters with no legitimate use in a SIP addr-spec
 * or E.164 number. Mirrors mm_resolve.c's uri_safe() denylist, minus the
 * mandatory scheme -- FORWARD targets are dial-strings, not only URIs. */
int mm_hook_forward_target_ok(const char *s)
{
	if (!s || !*s) return 0;
	return s[strcspn(s, ",|{}[]<>\\'\" \t\r\n")] == '\0';
}

/* PLAY_MEDIA target: "tone_stream://..." as-is, or a path relative to root. Every other scheme
 * (http://, shell_stream://, file_string://, ...) is refused, as are absolute paths, ".." segments
 * and FS variable/quoting syntax. The resolved file must exist and, after symlink resolution, lie
 * inside root. Returns 1 and fills out, else 0. */
int mm_hook_media_resolve(const char *root, const char *target, char *out, size_t n)
{
	char joined[PATH_MAX], rroot[PATH_MAX], rfile[PATH_MAX];
	size_t rl;

	if (!target || !*target || !out || !n) return 0;
	if (target[strcspn(target, "$`'\"\\{} \t\r\n")] != '\0') return 0;
	if (strstr(target, "://")) {
		if (strncasecmp(target, "tone_stream://", 14) || strlen(target) >= n) return 0;
		strcpy(out, target);
		return 1;
	}
	if (!root || !*root || target[0] == '/' || strstr(target, "..")) return 0;
	if (snprintf(joined, sizeof(joined), "%s/%s", root, target) >= (int)sizeof(joined)) return 0;
	if (!realpath(root, rroot) || !realpath(joined, rfile)) return 0;
	rl = strlen(rroot);
	if (strncmp(rfile, rroot, rl) || (rfile[rl] != '/' && rroot[rl - 1] != '/')) return 0;
	if (strlen(rfile) >= n) return 0;
	strcpy(out, rfile);
	return 1;
}

static mm_hook_err_t validate_one(const mm_hook_action_t *a)
{
	if (a->type <= MM_HOOK_ACT_NONE || a->type >= MM_HOOK_ACT_MAX)
		return MM_HOOK_ERR_UNKNOWN_TYPE;

	/* CRLF is checked on every free-text field of every action before any
	 * type-specific rule, so a new action type cannot forget it. */
	if (!mm_hook_value_ok(a->name)    || !mm_hook_value_ok(a->value) ||
	    !mm_hook_value_ok(a->regex)   || !mm_hook_value_ok(a->replace) ||
	    !mm_hook_value_ok(a->target))
		return MM_HOOK_ERR_CRLF;

	switch (a->type) {
	case MM_HOOK_ACT_ADD_HEADER:
	case MM_HOOK_ACT_REMOVE_HEADER:
		if (!*a->name) return MM_HOOK_ERR_MISSING_FIELD;
		if (!mm_hook_header_name_ok(a->name)) return MM_HOOK_ERR_BAD_HEADER_NAME;
		if (a->type == MM_HOOK_ACT_ADD_HEADER && !*a->value)
			return MM_HOOK_ERR_MISSING_FIELD;
		break;

	case MM_HOOK_ACT_MODIFY_HEADER:
		if (!*a->name) return MM_HOOK_ERR_MISSING_FIELD;
		if (!mm_hook_header_name_ok(a->name)) return MM_HOOK_ERR_BAD_HEADER_NAME;
		/* literal form (value) or regex form (regex[+replace]); replace may
		 * legitimately be empty, which is how a display name gets stripped. */
		if (!*a->value && !*a->regex) return MM_HOOK_ERR_MISSING_FIELD;
		break;

	case MM_HOOK_ACT_SET_VARIABLE:
	case MM_HOOK_ACT_EXPORT_VARIABLE:
		if (!*a->name) return MM_HOOK_ERR_MISSING_FIELD;
		if (!mm_hook_var_key_ok(a->name)) return MM_HOOK_ERR_RESERVED_VAR;
		break;

	case MM_HOOK_ACT_REJECT:
		if (a->code < 400 || a->code > 699) return MM_HOOK_ERR_BAD_CODE;
		break;

	case MM_HOOK_ACT_REDIRECT:
		if (!*a->target) return MM_HOOK_ERR_MISSING_FIELD;
		if (a->code && (a->code < 300 || a->code > 399))
			return MM_HOOK_ERR_BAD_CODE;
		break;

	case MM_HOOK_ACT_FORWARD:
		if (!*a->target) return MM_HOOK_ERR_MISSING_FIELD;
		if (!mm_hook_forward_target_ok(a->target)) return MM_HOOK_ERR_UNSAFE_TARGET;
		break;

	case MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE:
		if (!*a->target) return MM_HOOK_ERR_MISSING_FIELD;
		break;

	case MM_HOOK_ACT_ADD_BODY_PART:
		if (!*a->name)  return MM_HOOK_ERR_MISSING_FIELD;
		if (!mm_hook_content_type_ok(a->name)) return MM_HOOK_ERR_BAD_CONTENT_TYPE;
		if (!*a->value) return MM_HOOK_ERR_MISSING_FIELD;
		break;

	case MM_HOOK_ACT_MODIFY_SDP:
		if (!*a->target) return MM_HOOK_ERR_MISSING_FIELD;
		if (!mm_hook_media_tap_token_ok(a->target)) return MM_HOOK_ERR_UNSAFE_TARGET;
		break;

	default:
		break;   /* CONTINUE and DROP carry no fields */
	}
	return MM_HOOK_OK;
}

mm_hook_err_t mm_hook_plan_validate(const mm_hook_plan_t *p)
{
	int i, terminals = 0;

	if (!p || p->n < 0 || p->n > MM_HOOK_MAX_ACTIONS)
		return MM_HOOK_ERR_TOO_MANY;

	for (i = 0; i < p->n; i++) {
		mm_hook_err_t e = validate_one(&p->a[i]);
		if (e != MM_HOOK_OK) return e;
		if (mm_hook_act_is_terminal(p->a[i].type) && ++terminals > 1)
			return MM_HOOK_ERR_DUP_TERMINAL;
	}
	return MM_HOOK_OK;
}

int mm_hook_plan_terminal_index(const mm_hook_plan_t *p)
{
	int i;
	if (!p) return -1;
	for (i = 0; i < p->n; i++)
		if (mm_hook_act_is_terminal(p->a[i].type)) return i;
	return -1;
}

const char *mm_hook_err_str(mm_hook_err_t e)
{
	switch (e) {
	case MM_HOOK_OK:                   return "ok";
	case MM_HOOK_ERR_TOO_MANY:         return "too-many-actions";
	case MM_HOOK_ERR_UNKNOWN_TYPE:     return "unknown-action-type";
	case MM_HOOK_ERR_DUP_TERMINAL:     return "duplicate-terminal-action";
	case MM_HOOK_ERR_BAD_HEADER_NAME:  return "bad-header-name";
	case MM_HOOK_ERR_CRLF:             return "crlf-in-value";
	case MM_HOOK_ERR_RESERVED_VAR:     return "reserved-variable-key";
	case MM_HOOK_ERR_BAD_CODE:         return "bad-sip-code";
	case MM_HOOK_ERR_MISSING_FIELD:    return "missing-required-field";
	case MM_HOOK_ERR_BAD_CONTENT_TYPE: return "bad-content-type";
	case MM_HOOK_ERR_UNSAFE_TARGET:    return "unsafe-target";
	}
	return "unknown";
}
