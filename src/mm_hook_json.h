#ifndef MM_HOOK_JSON_H
#define MM_HOOK_JSON_H
#include <switch.h>
#include "mm_hook_plan.h"
#include "mm_config.h"

/* Builds the request body. Caller frees the returned string with
 * switch_safe_free(). Returns NULL only on allocation failure.
 * raw_xml may be NULL (ON_INVITE, where the Sh dip has not happened yet):
 * the user_data object is then omitted entirely rather than sent empty. */
char *mm_hook_json_build_request(switch_core_session_t *session,
                                 mm_hook_point_t point,
                                 const mm_hook_point_cfg_t *cfg,
                                 const char *node_id,
                                 const char *raw_xml,
                                 int response_code,
                                 const char *response_reason);

/* Parses a handler response into out. Returns MM_HOOK_OK only when the JSON
 * parsed AND mm_hook_plan_validate() accepted it -- validate-then-execute
 * (spec 4.2 rule 5) is enforced here so no caller can skip it. */
mm_hook_err_t mm_hook_json_parse_plan(const char *body, mm_hook_plan_t *out);

#endif
