#ifndef MM_CHARGING_H
#define MM_CHARGING_H
#include <switch.h>
#include "mm_config.h"

switch_status_t mm_charging_start(switch_core_session_t *session, mm_cfg_gen_t *gen);
void mm_charging_stop(switch_core_session_t *session);
void mm_charging_on_hangup(switch_event_t *event);
/* Immediate CCR-Update (party change, e.g. SRVCC) on the pinned diameter_session_id. */
void mm_charging_ccr_update(switch_core_session_t *session, const char *reason);
/* Process-global hit counter: MPS sessions exempted from an OCS-unreachable/CCR-failure deny
 * (either at CCR-I or CCR-U). Reset per process. */
void mm_charging_counts(uint32_t *mps_exempt);
/* Cancel all pending quota supervision tasks; call from module shutdown before unload. */
void mm_charging_shutdown(void);

/* AoC (TS 24.647): render the OCS Cost-Information as an advice-of-charge SIP INFO toward
 * the caller. subtype is "aoc-s"|"aoc-d"|"aoc-e". No-op if AoC not provisioned (mmtel_aoc
 * unset) or the subtype is not enabled. Logs MM_AOC. Requires a live session. */
void mm_aoc_send(switch_core_session_t *session, const char *subtype);

#endif
