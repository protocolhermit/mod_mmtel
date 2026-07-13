#ifndef MM_CHARGING_H
#define MM_CHARGING_H
#include <switch.h>
#include "mm_config.h"

switch_status_t mm_charging_start(switch_core_session_t *session, mm_cfg_gen_t *gen);
void mm_charging_stop(switch_core_session_t *session);
void mm_charging_on_hangup(switch_event_t *event);

#endif
