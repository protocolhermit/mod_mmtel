#ifndef MM_ANCHOR_H
#define MM_ANCHOR_H
#include <switch.h>
#include "mm_profile.h"

void mm_anchor_init(switch_memory_pool_t *pool);
void mm_anchor_shutdown(void);
int  mm_anchor_needs(mmtel_session_profile_t *p, int atcf_anchored);
void mm_anchor_register(const char *impu, const char *access_uuid,
                        const char *remote_uuid, const char *node_id,
                        int provisional, int emergency);
void mm_anchor_on_progress(switch_event_t *event);
switch_status_t mm_anchor_lookup(const char *impu, char *access_uuid,
                                 char *remote_uuid, size_t len);
typedef enum { MM_XFER_PS_TO_CS, MM_XFER_CS_TO_PS } mm_xfer_dir_t;
typedef struct {
	mm_xfer_dir_t dir;   /* stn-sr / e-stn-sr => PS->CS ; reverse-stn => CS->PS */
	int emergency;       /* e-stn-sr => 1 (EATF path) */
} mm_srvcc_xfer_t;

/* SRVCC/EATF handover: correlate the transfer INVITE to the anchored call for served_impu and
 * swap the served-user access leg per xfer->dir. SUCCESS if swapped, FALSE if rejected
 * (caller responds 404/305). */
switch_status_t mm_anchor_srvcc(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                const char *served_impu, const mm_srvcc_xfer_t *xfer);

/* Per-variant process-global handover counters (any arg may be NULL). */
void mm_anchor_counts(uint32_t *total, uint32_t *reverse, uint32_t *emerg,
                      uint32_t *alerting, uint32_t *video);
void mm_anchor_evict(const char *impu);
void mm_anchor_on_hangup(switch_event_t *event);
void mm_anchor_on_hold(switch_event_t *event);   /* CHANNEL_HOLD / CHANNEL_UNHOLD */
void mm_anchor_status(switch_stream_handle_t *stream);

#endif
