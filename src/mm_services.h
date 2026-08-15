#ifndef MM_SERVICES_H
#define MM_SERVICES_H
#include <switch.h>
#include "mm_config.h"
#include "mm_profile.h"
#include "mm_analysis.h"

typedef enum { MM_SVC_ALLOW = 0, MM_SVC_REJECT_603, MM_SVC_REJECT_433 } mm_svc_verdict_t;

int mm_services_caller_anonymous(switch_channel_t *channel);
int mm_services_bar_rule_hits(mm_bar_rule_t *r, const char *peer_e164, const char *peer_category,
							  int anonymous);
mm_svc_verdict_t mm_services_check_barring(mmtel_session_profile_t *p, int term,
										   const char *peer_e164, const char *peer_category,
										   int caller_anonymous);
void mm_services_apply_oir(switch_channel_t *channel, mmtel_session_profile_t *p);

switch_status_t mm_services_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								  mmtel_session_profile_t *p, mm_analysis_result_t *callee,
								  int term);

#endif
