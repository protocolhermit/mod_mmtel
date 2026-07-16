#ifndef MM_MEDIA_H
#define MM_MEDIA_H
#include <switch.h>
#include "mm_config.h"

/* Shared media mode (announcements, RBT/PRBT, CONF): "local" (FS renders) | "mrfp" (external, stub). */
/* Returned pointer is valid only while the caller holds gen (between mm_config_acquire/mm_config_release). */
const char *mm_media_mode(mm_cfg_gen_t *gen);

/* Announce-then-continue: establish early media on THIS leg and play the configured announcement
 * for `id`. Does NOT answer or hang up — the caller then rejects (barring) or relays the failure
 * (route-fail). Returns FALSE (caller falls back to a bare reject) if mode!=local, id unknown, or
 * playback fails. Fires MM_ANNOUNCE. */
switch_status_t mm_media_announce(switch_core_session_t *session, mm_cfg_gen_t *gen, const char *id);

/* Arm native early-media ringback on an anchored A-leg before the originate. Reads channel vars
 * mmtel_prbt (PRBT media spec, precedence) or mmtel_rbt=1 (network RBT -> configured tone) and sets
 * `ringback` + `instant_ringback`. No-op if mode!=local or neither var set. Fires MM_PRBT/MM_RBT. */
void mm_media_arm_ringback(switch_core_session_t *session, mm_cfg_gen_t *gen);

/* `mmtel media test <id|prbt:code>` debug resolver — writes one human line to the stream. */
void mm_media_test(mm_cfg_gen_t *gen, const char *arg, switch_stream_handle_t *stream);

/* `mmtel status` media counters. */
void mm_media_status(switch_stream_handle_t *stream);

void mm_media__count_ann(void);
void mm_media__count_rbt(void);
void mm_media__count_prbt(void);

#endif
