#ifndef MM_SUPP_H
#define MM_SUPP_H
#include <switch.h>
#include "mm_config.h"

/* CONF (TS 24.605): does this Request-URI match the configured conference-factory pattern? */
int mm_supp_is_conf(mm_cfg_gen_t *gen, const char *req_uri);

/* CONF: route the leg into a mod_conference room (local mode) or MRFP (later).
 * The room is named by the factory URI user-part so all callers to the same
 * factory URI join one ad-hoc room. Anchors media (drops bypass). */
switch_status_t mm_supp_conf_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								   const char *callee_raw);

#endif
