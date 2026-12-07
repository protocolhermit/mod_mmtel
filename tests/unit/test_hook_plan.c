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

/* Validation rules for handler-supplied action plans. The handler is a network
 * peer, so everything here is a trust boundary: a missed CRLF check is a SIP
 * header-injection hole, and a missed namespace check lets a handler overwrite
 * mmtel_anchor and corrupt pipeline state. */
#include "../../src/mm_hook_plan.h"
#include <assert.h>
#include <limits.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

static void add(mm_hook_plan_t *p, mm_hook_act_t t)
{
	memset(&p->a[p->n], 0, sizeof(p->a[p->n]));
	p->a[p->n].type = t;
	p->n++;
}

static void test_enum_roundtrip(void)
{
	assert(mm_hook_act_from_str("ADD_HEADER") == MM_HOOK_ACT_ADD_HEADER);
	assert(mm_hook_act_from_str("EXPORT_VARIABLE") == MM_HOOK_ACT_EXPORT_VARIABLE);
	assert(mm_hook_act_from_str("PLAY_MEDIA_THEN_CONTINUE") == MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE);
	assert(mm_hook_act_from_str("NOT_A_THING") == MM_HOOK_ACT_NONE);
	assert(mm_hook_act_from_str(NULL) == MM_HOOK_ACT_NONE);
	assert(!strcmp(mm_hook_act_name(MM_HOOK_ACT_REJECT), "REJECT"));
	assert(mm_hook_point_from_str("PRE_ROUTING") == MM_HOOK_PRE_ROUTING);
	assert(mm_hook_point_from_str("nope") == MM_HOOK_POINT_MAX);
	assert(!strcmp(mm_hook_point_name(MM_HOOK_POST_DIAL), "POST_DIAL"));
	printf("ok enum_roundtrip\n");
}

static void test_terminal_classification(void)
{
	assert(mm_hook_act_is_terminal(MM_HOOK_ACT_CONTINUE));
	assert(mm_hook_act_is_terminal(MM_HOOK_ACT_REJECT));
	assert(mm_hook_act_is_terminal(MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE));
	assert(!mm_hook_act_is_terminal(MM_HOOK_ACT_ADD_HEADER));
	assert(!mm_hook_act_is_terminal(MM_HOOK_ACT_EXPORT_VARIABLE));
	printf("ok terminal_classification\n");
}

/* Spec 4.2 rule 3: no terminal action means CONTINUE. A telemetry-only plan
 * must not need boilerplate. */
static void test_absent_terminal_is_continue(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_EXPORT_VARIABLE);
	strcpy(p.a[0].name, "cdr_flag");
	strcpy(p.a[0].value, "1");
	assert(mm_hook_plan_validate(&p) == MM_HOOK_OK);
	assert(mm_hook_plan_terminal_index(&p) == -1);
	printf("ok absent_terminal_is_continue\n");
}

/* Spec 4.2 rule 4: two terminals means the handler disagreed with itself.
 * Reject rather than silently pick one. */
static void test_duplicate_terminal_rejected(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_CONTINUE);
	add(&p, MM_HOOK_ACT_DROP);
	assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_DUP_TERMINAL);
	printf("ok duplicate_terminal_rejected\n");
}

static void test_terminal_index_found(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_SET_VARIABLE);
	strcpy(p.a[0].name, "x"); strcpy(p.a[0].value, "y");
	add(&p, MM_HOOK_ACT_REJECT);
	p.a[1].code = 603;
	strcpy(p.a[1].value, "Decline");
	assert(mm_hook_plan_validate(&p) == MM_HOOK_OK);
	assert(mm_hook_plan_terminal_index(&p) == 1);
	printf("ok terminal_index_found\n");
}

static void test_header_name_grammar(void)
{
	assert(mm_hook_header_name_ok("P-Asserted-Identity"));
	assert(mm_hook_header_name_ok("X-Custom_Tag"));
	assert(mm_hook_header_name_ok("From"));
	assert(!mm_hook_header_name_ok(""));
	assert(!mm_hook_header_name_ok(NULL));
	assert(!mm_hook_header_name_ok("Bad Name"));       /* space */
	assert(!mm_hook_header_name_ok("Bad:Name"));       /* colon ends a header */
	assert(!mm_hook_header_name_ok("Bad\r\nInjected")); /* the whole point */
	printf("ok header_name_grammar\n");
}

/* A value carrying CRLF lets a handler append arbitrary headers to the
 * outbound request. This is the single most important check in the file. */
static void test_crlf_injection_rejected(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_ADD_HEADER);
	strcpy(p.a[0].name, "X-Tag");
	strcpy(p.a[0].value, "ok\r\nRoute: <sip:evil@attacker>");
	assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_CRLF);

	assert(mm_hook_value_ok("plain value"));
	assert(!mm_hook_value_ok("has\rCR"));
	assert(!mm_hook_value_ok("has\nLF"));
	printf("ok crlf_injection_rejected\n");
}

static void test_reserved_var_namespace(void)
{
	assert(mm_hook_var_key_ok("cdr_custom_oir"));
	assert(mm_hook_var_key_ok("mmtel_hook_anything"));   /* explicitly carved out */
	assert(!mm_hook_var_key_ok("mmtel_anchor"));         /* pipeline state */
	assert(!mm_hook_var_key_ok("mmtel_served_impu"));
	assert(!mm_hook_var_key_ok(""));
	assert(!mm_hook_var_key_ok(NULL));

	{
		mm_hook_plan_t p = {0};
		add(&p, MM_HOOK_ACT_SET_VARIABLE);
		strcpy(p.a[0].name, "mmtel_anchor");
		strcpy(p.a[0].value, "0");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_RESERVED_VAR);
	}
	printf("ok reserved_var_namespace\n");
}

/* Spec 4.3: 3xx is REDIRECT, not REJECT. */
static void test_reject_code_range(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_REJECT);
	p.a[0].code = 302;
	assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_BAD_CODE);
	p.a[0].code = 700;
	assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_BAD_CODE);
	p.a[0].code = 486;
	assert(mm_hook_plan_validate(&p) == MM_HOOK_OK);
	printf("ok reject_code_range\n");
}

static void test_missing_required_fields(void)
{
	{	mm_hook_plan_t p = {0};
		add(&p, MM_HOOK_ACT_FORWARD);            /* no target */
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};                  /* FORWARD, leg-injection attempt */
		add(&p, MM_HOOK_ACT_FORWARD);
		strcpy(p.a[0].target, "1000,{execute_on_answer=system(rm)}sofia/gw/x");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_UNSAFE_TARGET); }
	{	mm_hook_plan_t p = {0};                  /* FORWARD, valid */
		add(&p, MM_HOOK_ACT_FORWARD);
		strcpy(p.a[0].target, "sip:+911140445070");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_OK); }
	{	mm_hook_plan_t p = {0};
		add(&p, MM_HOOK_ACT_REMOVE_HEADER);      /* no name */
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};
		add(&p, MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE); /* no media */
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};
		add(&p, MM_HOOK_ACT_MODIFY_HEADER);      /* neither value nor regex */
		strcpy(p.a[0].name, "From");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};                  /* regex form is valid */
		add(&p, MM_HOOK_ACT_MODIFY_HEADER);
		strcpy(p.a[0].name, "From");
		strcpy(p.a[0].regex, "^\"[^\"]*\" ");
		strcpy(p.a[0].replace, "");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_OK); }
	printf("ok missing_required_fields\n");
}

static void test_unknown_type_rejected(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_NONE);
	assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_UNKNOWN_TYPE);
	printf("ok unknown_type_rejected\n");
}

static void test_too_many_actions(void)
{
	mm_hook_plan_t p = {0};
	p.n = MM_HOOK_MAX_ACTIONS + 1;
	assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_TOO_MANY);
	printf("ok too_many_actions\n");
}

/* Spec 3.1. Illegality is not a validation failure -- it is a per-point mask
 * applied at execution time, so a plan written for PRE_ROUTING still validates
 * when it arrives at POST_DIAL, it just does less. */
static void test_legality_mask(void)
{
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_ADD_HEADER, MM_HOOK_PRE_ROUTING));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_ADD_HEADER, MM_HOOK_ON_RESPONSE));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_ADD_HEADER, MM_HOOK_POST_DIAL));

	assert(mm_hook_act_legal_at(MM_HOOK_ACT_EXPORT_VARIABLE, MM_HOOK_POST_DIAL));

	assert(mm_hook_act_legal_at(MM_HOOK_ACT_REJECT, MM_HOOK_PRE_ANSWER));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_REJECT, MM_HOOK_ON_RESPONSE));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_DROP, MM_HOOK_ON_RESPONSE));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_DROP, MM_HOOK_POST_DIAL));

	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_FORWARD, MM_HOOK_ON_RESPONSE));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_FORWARD, MM_HOOK_ON_INVITE));

	assert(mm_hook_act_legal_at(MM_HOOK_ACT_ADD_BODY_PART, MM_HOOK_ON_INVITE));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_ADD_BODY_PART, MM_HOOK_PRE_ROUTING));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_ADD_BODY_PART, MM_HOOK_PRE_ANSWER));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_ADD_BODY_PART, MM_HOOK_ON_RESPONSE));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_ADD_BODY_PART, MM_HOOK_POST_DIAL));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_MODIFY_SDP, MM_HOOK_ON_INVITE));
	assert(mm_hook_act_legal_at(MM_HOOK_ACT_MODIFY_SDP, MM_HOOK_PRE_ROUTING));
	/* Narrower than ADD_BODY_PART: PRE_ANSWER's hook dispatch runs after the
	 * anchor-decision window MODIFY_SDP depends on has already closed. */
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_MODIFY_SDP, MM_HOOK_PRE_ANSWER));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_MODIFY_SDP, MM_HOOK_ON_RESPONSE));
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_MODIFY_SDP, MM_HOOK_POST_DIAL));
	printf("ok legality_mask\n");
}

/* Content-type grammar: token "/" token. A handler-supplied content type is
 * spliced into a channel-variable name, so anything outside the grammar is
 * refused rather than sanitised. */
static void test_content_type_grammar(void)
{
	assert(mm_hook_content_type_ok("application/pidf+xml"));
	assert(mm_hook_content_type_ok("text/plain"));
	assert(mm_hook_content_type_ok("application/vnd.3gpp.mcptt-info+xml"));
	assert(!mm_hook_content_type_ok(""));
	assert(!mm_hook_content_type_ok(NULL));
	assert(!mm_hook_content_type_ok("noslash"));
	assert(!mm_hook_content_type_ok("/leading"));
	assert(!mm_hook_content_type_ok("trailing/"));
	assert(!mm_hook_content_type_ok("two/slashes/here"));
	assert(!mm_hook_content_type_ok("has space/plain"));
	assert(!mm_hook_content_type_ok("bad\r\n/plain"));
	printf("ok content_type_grammar\n");
}

/* The tap token becomes part of a filesystem path. Traversal and separators
 * must be impossible by construction, not filtered after the fact. */
static void test_media_tap_token_grammar(void)
{
	assert(mm_hook_media_tap_token_ok("tap1"));
	assert(mm_hook_media_tap_token_ok("W2-recording_01"));
	assert(!mm_hook_media_tap_token_ok(""));
	assert(!mm_hook_media_tap_token_ok(NULL));
	assert(!mm_hook_media_tap_token_ok("../../etc/passwd"));
	assert(!mm_hook_media_tap_token_ok("has/slash"));
	assert(!mm_hook_media_tap_token_ok("has\\backslash"));
	assert(!mm_hook_media_tap_token_ok("has.dot"));
	assert(!mm_hook_media_tap_token_ok("has space"));
	assert(!mm_hook_media_tap_token_ok(
		"0123456789012345678901234567890123456789012345678901234567890123456789"));  /* 70 > 64 */
	{	/* pin the exact boundary: 64 chars accepted, 65 rejected */
		char exact64[65], over65[66];
		memset(exact64, 'a', 64); exact64[64] = '\0';
		memset(over65, 'a', 65); over65[65] = '\0';
		assert(mm_hook_media_tap_token_ok(exact64));
		assert(!mm_hook_media_tap_token_ok(over65));
	}
	printf("ok media_tap_token_grammar\n");
}

/* The target becomes a raw fragment of the gateway dial-string
 * mm_services_route() builds. Leg separators and channel-var block
 * delimiters must be impossible by construction, not filtered after
 * the fact -- same reasoning as the media-tap token. */
static void test_forward_target_grammar(void)
{
	assert(mm_hook_forward_target_ok("sip:+911140445070"));
	assert(mm_hook_forward_target_ok("+15551234567"));
	assert(mm_hook_forward_target_ok("alice@example.com"));
	assert(!mm_hook_forward_target_ok(""));
	assert(!mm_hook_forward_target_ok(NULL));
	assert(!mm_hook_forward_target_ok("1000,{execute_on_answer=system(rm)}sofia/gw/x")); /* leg injection */
	assert(!mm_hook_forward_target_ok("1000,sofia/gateway/evil/2000"));                  /* extra leg */
	assert(!mm_hook_forward_target_ok("{ignore_early_media=false}1000"));                /* var block */
	assert(!mm_hook_forward_target_ok("has space"));
	assert(!mm_hook_forward_target_ok("bad\r\ninjected"));
	assert(!mm_hook_forward_target_ok("pipe|here"));
	assert(!mm_hook_forward_target_ok("quote'here"));
	printf("ok forward_target_grammar\n");
}

/* Both action types are now executable, so their required fields are load-
 * bearing: a plan missing them must be refused, not silently half-applied. */
static void test_media_resolve(void)
{
	char d[] = "/tmp/mmhookXXXXXX", f[300], o[PATH_MAX], l[300];
	FILE *fp;
	assert(mkdtemp(d));
	snprintf(f, sizeof f, "%s/a.wav", d);
	fp = fopen(f, "w"); assert(fp); fclose(fp);
	snprintf(l, sizeof l, "%s/esc.wav", d);
	assert(symlink("/etc/passwd", l) == 0);

	assert(mm_hook_media_resolve(d, "a.wav", o, sizeof o));
	assert(mm_hook_media_resolve(d, "tone_stream://%(100,0,440)", o, sizeof o));
	assert(mm_hook_media_resolve(d, "tone_stream://L=1;%(100,0,440)", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "/etc/passwd", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "../a.wav", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "esc.wav", o, sizeof o));            /* symlink escape */
	assert(!mm_hook_media_resolve(d, "missing.wav", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "http://evil/x", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "shell_stream://id", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "file://a.wav", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "a.wav${x}", o, sizeof o));
	assert(!mm_hook_media_resolve("", "a.wav", o, sizeof o));
	assert(!mm_hook_media_resolve(d, "", o, sizeof o));
	unlink(f); unlink(l); rmdir(d);
	printf("ok media_resolve\n");
}

static void test_body_actions_validate(void)
{
	{	mm_hook_plan_t p = {0};                  /* ADD_BODY_PART, no content type */
		add(&p, MM_HOOK_ACT_ADD_BODY_PART);
		strcpy(p.a[0].value, "<xml/>");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};                  /* ADD_BODY_PART, no body */
		add(&p, MM_HOOK_ACT_ADD_BODY_PART);
		strcpy(p.a[0].name, "application/pidf+xml");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};                  /* ADD_BODY_PART, bad content type */
		add(&p, MM_HOOK_ACT_ADD_BODY_PART);
		strcpy(p.a[0].name, "notacontenttype");
		strcpy(p.a[0].value, "<xml/>");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_BAD_CONTENT_TYPE); }
	{	mm_hook_plan_t p = {0};                  /* ADD_BODY_PART, valid */
		add(&p, MM_HOOK_ACT_ADD_BODY_PART);
		strcpy(p.a[0].name, "application/pidf+xml");
		strcpy(p.a[0].value, "<presence/>");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_OK); }
	{	mm_hook_plan_t p = {0};                  /* MODIFY_SDP, no target */
		add(&p, MM_HOOK_ACT_MODIFY_SDP);
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_MISSING_FIELD); }
	{	mm_hook_plan_t p = {0};                  /* MODIFY_SDP, traversal attempt */
		add(&p, MM_HOOK_ACT_MODIFY_SDP);
		strcpy(p.a[0].target, "../../etc/passwd");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_ERR_UNSAFE_TARGET); }
	{	mm_hook_plan_t p = {0};                  /* MODIFY_SDP, valid */
		add(&p, MM_HOOK_ACT_MODIFY_SDP);
		strcpy(p.a[0].target, "tap1");
		assert(mm_hook_plan_validate(&p) == MM_HOOK_OK); }

	/* Non-terminal: a plan may carry one of these AND a terminal action. */
	{	mm_hook_plan_t p = {0};
		add(&p, MM_HOOK_ACT_ADD_BODY_PART);
		strcpy(p.a[0].name, "text/plain");
		strcpy(p.a[0].value, "hello");
		add(&p, MM_HOOK_ACT_CONTINUE);
		assert(mm_hook_plan_validate(&p) == MM_HOOK_OK);
		assert(mm_hook_plan_terminal_index(&p) == 1); }
	assert(!mm_hook_act_is_terminal(MM_HOOK_ACT_ADD_BODY_PART));
	assert(!mm_hook_act_is_terminal(MM_HOOK_ACT_MODIFY_SDP));
	printf("ok body_actions_validate\n");
}

int main(void)
{
	test_enum_roundtrip();
	test_terminal_classification();
	test_absent_terminal_is_continue();
	test_duplicate_terminal_rejected();
	test_terminal_index_found();
	test_header_name_grammar();
	test_crlf_injection_rejected();
	test_reserved_var_namespace();
	test_reject_code_range();
	test_missing_required_fields();
	test_unknown_type_rejected();
	test_too_many_actions();
	test_legality_mask();
	test_content_type_grammar();
	test_media_tap_token_grammar();
	test_forward_target_grammar();
	test_body_actions_validate();
	test_media_resolve();
	printf("ALL PASS\n");
	return 0;
}
