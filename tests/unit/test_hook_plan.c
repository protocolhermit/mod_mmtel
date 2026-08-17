/* Validation rules for handler-supplied action plans. The handler is a network
 * peer, so everything here is a trust boundary: a missed CRLF check is a SIP
 * header-injection hole, and a missed namespace check lets a handler overwrite
 * mmtel_anchor and corrupt pipeline state. */
#include "../../src/mm_hook_plan.h"
#include <assert.h>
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
	printf("ok legality_mask\n");
}

/* Spec 4.4: reserved body actions validate cleanly so a plan from a future
 * handler degrades instead of failing the whole call. */
static void test_reserved_body_actions_validate(void)
{
	mm_hook_plan_t p = {0};
	add(&p, MM_HOOK_ACT_MODIFY_SDP);
	assert(mm_hook_plan_validate(&p) == MM_HOOK_OK);
	assert(!mm_hook_act_legal_at(MM_HOOK_ACT_MODIFY_SDP, MM_HOOK_PRE_ROUTING));
	printf("ok reserved_body_actions_validate\n");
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
	test_reserved_body_actions_validate();
	printf("ALL PASS\n");
	return 0;
}
