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

#ifndef MM_HOOK_PLAN_H
#define MM_HOOK_PLAN_H
#include <stddef.h>

/* Pure plan model + validation rules for the external policy hook.
 *
 * This unit is deliberately FreeSWITCH-free AND JSON-free so it compiles and
 * tests standalone (same reasoning as mm_cfg_blob.c). Every rule that decides
 * whether an untrusted handler response is safe to execute lives here, which
 * is exactly the code that most needs isolated tests. */

#define MM_HOOK_MAX_ACTIONS 32
#define MM_HOOK_NAME_MAX    128
#define MM_HOOK_VALUE_MAX   1024
#define MM_HOOK_TARGET_MAX  512

typedef enum {
	MM_HOOK_ON_INVITE = 0,
	MM_HOOK_PRE_ROUTING,
	MM_HOOK_PRE_ANSWER,
	MM_HOOK_ON_RESPONSE,
	MM_HOOK_POST_DIAL,
	MM_HOOK_POINT_MAX
} mm_hook_point_t;

typedef enum {
	MM_HOOK_ACT_NONE = 0,
	/* mutations (non-terminal) */
	MM_HOOK_ACT_ADD_HEADER,
	MM_HOOK_ACT_MODIFY_HEADER,
	MM_HOOK_ACT_REMOVE_HEADER,
	MM_HOOK_ACT_SET_VARIABLE,
	MM_HOOK_ACT_EXPORT_VARIABLE,
	/* reserved: parsed, validated, then logged and ignored (spec 4.4) */
	MM_HOOK_ACT_ADD_BODY_PART,
	MM_HOOK_ACT_MODIFY_SDP,
	/* terminal */
	MM_HOOK_ACT_CONTINUE,
	MM_HOOK_ACT_DROP,
	MM_HOOK_ACT_REJECT,
	MM_HOOK_ACT_FORWARD,
	MM_HOOK_ACT_REDIRECT,
	MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE,
	MM_HOOK_ACT_MAX
} mm_hook_act_t;

typedef struct {
	mm_hook_act_t type;
	char name[MM_HOOK_NAME_MAX];      /* header name | channel-var key */
	char value[MM_HOOK_VALUE_MAX];    /* header value | var value | reject reason */
	char regex[MM_HOOK_NAME_MAX];     /* MODIFY_HEADER regex form */
	char replace[MM_HOOK_VALUE_MAX];  /* MODIFY_HEADER regex form */
	char target[MM_HOOK_TARGET_MAX];  /* forward/redirect target | media path */
	int  code;                        /* reject/redirect SIP code */
} mm_hook_action_t;

typedef struct {
	mm_hook_action_t a[MM_HOOK_MAX_ACTIONS];
	int n;
} mm_hook_plan_t;

typedef enum {
	MM_HOOK_OK = 0,
	MM_HOOK_ERR_TOO_MANY,
	MM_HOOK_ERR_UNKNOWN_TYPE,
	MM_HOOK_ERR_DUP_TERMINAL,
	MM_HOOK_ERR_BAD_HEADER_NAME,
	MM_HOOK_ERR_CRLF,
	MM_HOOK_ERR_RESERVED_VAR,
	MM_HOOK_ERR_BAD_CODE,
	MM_HOOK_ERR_MISSING_FIELD,
	MM_HOOK_ERR_BAD_CONTENT_TYPE,
	MM_HOOK_ERR_UNSAFE_TARGET
} mm_hook_err_t;

const char     *mm_hook_err_str(mm_hook_err_t e);
const char     *mm_hook_point_name(mm_hook_point_t p);
mm_hook_point_t mm_hook_point_from_str(const char *s); /* MM_HOOK_POINT_MAX if unknown */
mm_hook_act_t   mm_hook_act_from_str(const char *s);   /* MM_HOOK_ACT_NONE if unknown */
const char     *mm_hook_act_name(mm_hook_act_t a);
int             mm_hook_act_is_terminal(mm_hook_act_t a);
int             mm_hook_act_legal_at(mm_hook_act_t a, mm_hook_point_t p);
int             mm_hook_header_name_ok(const char *n);  /* RFC 3261 token */
int             mm_hook_value_ok(const char *v);        /* no CR, no LF */
int             mm_hook_var_key_ok(const char *k);      /* mmtel_* reserved */
/* ADD_BODY_PART's content type: token "/" token. Spliced verbatim into a
 * "<content-type>:<body>" pair pushed onto the stacked sip_multipart
 * channel variable (see apply_one() in mm_hook.c), so it is validated, not
 * sanitised -- and must stay colon-free, since apply_one() relies on that
 * to split correctly. */
int             mm_hook_content_type_ok(const char *s);
/* MODIFY_SDP's sink token: alnum/'-'/'_' only, max 64. Becomes part of a
 * filesystem path, so '/', '\' and '.' are refused -- ".." traversal is
 * impossible by construction rather than filtered after the fact. */
int             mm_hook_media_tap_token_ok(const char *s);
/* FORWARD's target: no dial-string leg/quoting metacharacters. Scheme
 * (sip:/sips:/tel:) is optional -- mm_services_route() accepts bare dialstrings. */
int             mm_hook_forward_target_ok(const char *s);
/* PLAY_MEDIA target confinement: tone_stream:// or a file under root (realpath-checked). */
int             mm_hook_media_resolve(const char *root, const char *target, char *out, size_t n);

/* Validates the whole plan. MM_HOOK_OK means every action is safe to execute. */
mm_hook_err_t   mm_hook_plan_validate(const mm_hook_plan_t *p);

/* Index of the single terminal action, or -1 meaning implicit CONTINUE.
 * Only meaningful on a plan that already passed mm_hook_plan_validate(). */
int             mm_hook_plan_terminal_index(const mm_hook_plan_t *p);

#endif
