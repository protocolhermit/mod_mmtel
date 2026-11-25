#ifndef MM_OCS_RESULT_H
#define MM_OCS_RESULT_H

/* How the AS reacts to a credit-control answer's Result-Code (RFC 4006 §9.1, TS 32.299).
 * mod_diameter reports diameter_result=OK for ANY answer (even errors), so the code is the
 * only signal: 2xxx grants; explicit denials end the call regardless of on_ocs_failure;
 * "not applicable" continues uncharged; anything else (3002 undeliverable, 3004 busy,
 * other 4xxx/5xxx, missing code) means the OCS did not really answer -> failure policy. */
typedef enum { MM_OCS_GRANT, MM_OCS_DENY, MM_OCS_NA, MM_OCS_FAIL } mm_ocs_class_t;

static inline mm_ocs_class_t mm_ocs_classify(int code)
{
	if (code >= 2000 && code < 3000) return MM_OCS_GRANT;
	if (code == 4010 || code == 4012 || code == 5003) return MM_OCS_DENY; /* END_USER_SERVICE_DENIED, CREDIT_LIMIT_REACHED, AUTHORIZATION_REJECTED */
	if (code == 4011) return MM_OCS_NA;                                   /* CREDIT_CONTROL_NOT_APPLICABLE */
	return MM_OCS_FAIL;
}

#endif
