#ifndef MM_CCBS_H
#define MM_CCBS_H
#include <switch.h>
#include "mm_config.h"

/* Writes a Redis-backed pending-recall record for <callee_impu, caller_impu>, TTL ttl_s.
 * Called on a busy/no-answer failure when the caller's own profile has ccbs_active (busy)
 * or ccnr_active (no-answer). Fails open (no-op) if Redis is unreachable. */
void mm_ccbs_register(const char *caller_impu, const char *callee_impu,
                      const char *target, int ttl_s);

/* Call once at module load, before any registration can occur — the pool backs the
 * detached recall threads spawned by mm_ccbs_on_register(). */
void mm_ccbs_init(switch_memory_pool_t *pool);

/* Called from mm_reg_register() right after a live (non-removal) contact is upserted for
 * impu. Scans for pending recall records keyed to impu and spawns one background recall
 * attempt per hit; each record is single-shot (deleted once scanned, never re-armed). */
void mm_ccbs_on_register(const char *impu);

#endif
