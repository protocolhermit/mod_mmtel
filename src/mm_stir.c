#include "mm_stir.h"

static uint32_t g_signed = 0, g_pass = 0, g_fail = 0, g_spam = 0;

void mm_stir_counts(uint32_t *s, uint32_t *p, uint32_t *f, uint32_t *sp)
{
	if (s) *s = g_signed; if (p) *p = g_pass; if (f) *f = g_fail; if (sp) *sp = g_spam;
}

switch_status_t mm_stir_sign(mm_cfg_gen_t *gen, const char *orig_tn, const char *dest_tn,
                             char *out, size_t outlen)
{ (void)gen; (void)orig_tn; (void)dest_tn; if (out && outlen) *out = '\0'; return SWITCH_STATUS_FALSE; }

mm_stir_verstat_t mm_stir_verify(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *identity,
                                 const char *dest_tn, char *a, size_t al, char *r, size_t rl)
{ (void)gen; (void)redis; (void)identity; (void)dest_tn; if (a&&al)*a='\0'; if (r&&rl) switch_set_string(r, "unimpl"); return MM_STIR_VS_NONE; }

int mm_stir_spam_check(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *caller_tn, int *sc)
{ (void)gen; (void)redis; (void)caller_tn; if (sc) *sc = 0; return 0; }

EVP_PKEY *mm_stir_cert_resolve(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *x5u, char *r, size_t rl)
{ (void)gen; (void)redis; (void)x5u; if (r&&rl) switch_set_string(r, "unimpl"); return NULL; }
