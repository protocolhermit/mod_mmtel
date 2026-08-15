#ifndef MM_CCBS_H
#define MM_CCBS_H
#include <switch.h>
#include "mm_config.h"

/* Writes a Redis-backed pending-recall record for <callee_impu, caller_impu>, TTL ttl_s.
 * Called on a busy/no-answer failure when the caller's own profile has ccbs_active (busy)
 * or ccnr_active (no-answer). Fails open (no-op) if Redis is unreachable. */
void mm_ccbs_register(const char *caller_impu, const char *callee_impu,
                      const char *target, int ttl_s);

#endif
