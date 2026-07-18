#ifndef MM_STIR_H
#define MM_STIR_H
#include <switch.h>
#include "mm_config.h"
#include "mm_redis.h"

/* ponytail: mm_redis_t is a placeholder for the per-call redis handle Tasks 2-4 will use;
 * the existing redis API is a module singleton (no handle type yet). Forward-declare so
 * the interface compiles; the real type lands when mm_redis grows a handle. */
typedef struct mm_redis_handle mm_redis_t;

typedef enum { MM_STIR_VS_NONE, MM_STIR_VS_PASSED, MM_STIR_VS_FAILED } mm_stir_verstat_t;

/* STI-AS: build + ES256-sign a SHAKEN PASSporT, return the full Identity header value in out. */
switch_status_t mm_stir_sign(mm_cfg_gen_t *gen, const char *orig_tn, const char *dest_tn,
                             char *out, size_t outlen);

/* STI-VS: verify an Identity header; fills verstat + a short reason token (bounded, caller buf). */
mm_stir_verstat_t mm_stir_verify(mm_cfg_gen_t *gen, mm_redis_t *redis,
                                 const char *identity, const char *dest_tn,
                                 char *attest_out, size_t attestlen,
                                 char *reason_out, size_t reasonlen);

/* Spam gate: 1 = reroute, 0 = ring. caller_tn = normalized E.164. */
int mm_stir_spam_check(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *caller_tn, int *score_out);

/* Resolve the signing cert for an x5u behind the mode seam. Returns a *referenced* EVP_PKEY the
 * caller must EVP_PKEY_free, or NULL. */
EVP_PKEY *mm_stir_cert_resolve(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *x5u,
                               char *reason_out, size_t reasonlen);

void mm_stir_counts(uint32_t *signed_ct, uint32_t *pass_ct, uint32_t *fail_ct, uint32_t *spam_ct);

#endif
