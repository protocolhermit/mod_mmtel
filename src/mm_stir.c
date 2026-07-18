#include "mm_stir.h"
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/bn.h>
#include <openssl/sha.h>

static uint32_t g_signed = 0, g_pass = 0, g_fail = 0, g_spam = 0;

void mm_stir_counts(uint32_t *s, uint32_t *p, uint32_t *f, uint32_t *sp)
{
	if (s) *s = g_signed; if (p) *p = g_pass; if (f) *f = g_fail; if (sp) *sp = g_spam;
}

/* bounded [+0-9] filter (mm_analysis clean_digits is static; keep a local copy) */
static void stir_digits(char *dst, size_t dstlen, const char *src)
{
	size_t j = 0;
	if (!dst || !dstlen) return;
	for (; src && *src && j + 1 < dstlen; src++)
		if ((*src >= '0' && *src <= '9') || (*src == '+' && j == 0)) dst[j++] = *src;
	dst[j] = '\0';
}

/* RFC 7515 base64url (no padding). Returns bytes written, -1 on overflow. */
static int b64url_encode(const unsigned char *in, size_t inlen, char *out, size_t outlen)
{
	switch_size_t n = 0; size_t i;
	if (switch_b64_encode((unsigned char *)in, inlen, (unsigned char *)out, outlen) != SWITCH_STATUS_SUCCESS)
		return -1;
	n = strlen(out);
	for (i = 0; i < n; i++) { if (out[i] == '+') out[i] = '-'; else if (out[i] == '/') out[i] = '_'; }
	while (n && out[n - 1] == '=') out[--n] = '\0';   /* strip padding */
	return (int)n;
}

/* base64url-decode into out; returns byte length or -1. Translates -_ back to +/ and re-pads. */
static int b64url_decode(const char *in, unsigned char *out, size_t outlen)
{
	char tmp[4096]; size_t n = strlen(in), i, pad;
	if (n + 4 >= sizeof(tmp)) return -1;
	for (i = 0; i < n; i++) { char c = in[i]; tmp[i] = (c == '-') ? '+' : (c == '_') ? '/' : c; }
	pad = (4 - (n % 4)) % 4;
	for (i = 0; i < pad; i++) tmp[n + i] = '=';
	tmp[n + pad] = '\0';
	return switch_b64_decode(tmp, (char *)out, outlen);   /* returns decoded length */
}

/* Convert a DER ECDSA signature to fixed 64-byte JOSE R||S. Returns 0 on success. */
static int ecdsa_der_to_jose(const unsigned char *der, size_t derlen, unsigned char jose[64])
{
	ECDSA_SIG *sig = NULL; const unsigned char *p = der;
	const BIGNUM *r, *s; int rn, sn;
	memset(jose, 0, 64);
	if (!(sig = d2i_ECDSA_SIG(NULL, &p, (long)derlen))) return -1;
	ECDSA_SIG_get0(sig, &r, &s);
	rn = BN_num_bytes(r); sn = BN_num_bytes(s);
	if (rn > 32 || sn > 32) { ECDSA_SIG_free(sig); return -1; }
	BN_bn2bin(r, jose + (32 - rn));
	BN_bn2bin(s, jose + 32 + (32 - sn));
	ECDSA_SIG_free(sig);
	return 0;
}

/* Convert 64-byte JOSE R||S to a DER ECDSA signature. Caller OPENSSL_free()s *der. Returns len or -1. */
static int ecdsa_jose_to_der(const unsigned char jose[64], unsigned char **der)
{
	ECDSA_SIG *sig = ECDSA_SIG_new();
	BIGNUM *r = BN_bin2bn(jose, 32, NULL), *s = BN_bin2bn(jose + 32, 32, NULL);
	int len;
	if (!sig || !r || !s) { if (sig) ECDSA_SIG_free(sig); if (r) BN_free(r); if (s) BN_free(s); return -1; }
	ECDSA_SIG_set0(sig, r, s);   /* takes ownership of r,s */
	*der = NULL;
	len = i2d_ECDSA_SIG(sig, der);
	ECDSA_SIG_free(sig);
	return len;
}

switch_status_t mm_stir_sign(mm_cfg_gen_t *gen, const char *orig_tn, const char *dest_tn,
                             char *out, size_t outlen)
{
	mm_stir_cfg_t *st = &gen->stir;
	char od[64], dd[64], hdr[512], claims[768], input[2048];
	char b64h[768], b64c[1024], b64s[128], uuid[SWITCH_UUID_FORMATTED_LENGTH + 1];
	unsigned char digest[SHA256_DIGEST_LENGTH], *der = NULL, jose[64];
	EVP_MD_CTX *md = NULL; size_t derlen = 0; int rc = SWITCH_STATUS_FALSE;
	switch_uuid_t uu;

	if (!st->as_enabled || !st->as_key || zstr(orig_tn) || zstr(dest_tn)) return SWITCH_STATUS_FALSE;
	stir_digits(od, sizeof(od), orig_tn);
	stir_digits(dd, sizeof(dd), dest_tn);
	switch_uuid_get(&uu); switch_uuid_format(uuid, &uu);

	switch_snprintf(hdr, sizeof(hdr),
		"{\"alg\":\"ES256\",\"typ\":\"passport\",\"ppt\":\"shaken\",\"x5u\":\"%s\"}", st->as_x5u);
	switch_snprintf(claims, sizeof(claims),
		"{\"attest\":\"%s\",\"dest\":{\"tn\":[\"%s\"]},\"iat\":%ld,\"orig\":{\"tn\":\"%s\"},\"origid\":\"%s\"}",
		st->as_attest, dd, (long)switch_epoch_time_now(NULL), od, uuid);

	if (b64url_encode((unsigned char *)hdr, strlen(hdr), b64h, sizeof(b64h)) < 0) return SWITCH_STATUS_FALSE;
	if (b64url_encode((unsigned char *)claims, strlen(claims), b64c, sizeof(b64c)) < 0) return SWITCH_STATUS_FALSE;
	switch_snprintf(input, sizeof(input), "%s.%s", b64h, b64c);

	SHA256((unsigned char *)input, strlen(input), digest);
	if (!(md = EVP_MD_CTX_new())) return SWITCH_STATUS_FALSE;
	if (EVP_DigestSignInit(md, NULL, EVP_sha256(), NULL, st->as_key) == 1 &&
	    EVP_DigestSign(md, NULL, &derlen, (unsigned char *)input, strlen(input)) == 1 &&
	    (der = malloc(derlen)) != NULL &&
	    EVP_DigestSign(md, der, &derlen, (unsigned char *)input, strlen(input)) == 1 &&
	    ecdsa_der_to_jose(der, derlen, jose) == 0 &&
	    b64url_encode(jose, sizeof(jose), b64s, sizeof(b64s)) > 0) {
		switch_snprintf(out, outlen, "%s.%s.%s;info=<%s>;alg=ES256;ppt=shaken", b64h, b64c, b64s, st->as_x5u);
		g_signed++;
		rc = SWITCH_STATUS_SUCCESS;
	}
	if (der) free(der);
	EVP_MD_CTX_free(md);
	return rc;
}

mm_stir_verstat_t mm_stir_verify(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *identity,
                                 const char *dest_tn, char *a, size_t al, char *r, size_t rl)
{ (void)gen; (void)redis; (void)identity; (void)dest_tn; if (a&&al)*a='\0'; if (r&&rl) switch_set_string(r, "unimpl"); return MM_STIR_VS_NONE; }

int mm_stir_spam_check(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *caller_tn, int *sc)
{ (void)gen; (void)redis; (void)caller_tn; if (sc) *sc = 0; return 0; }

EVP_PKEY *mm_stir_cert_resolve(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *x5u, char *r, size_t rl)
{ (void)gen; (void)redis; (void)x5u; if (r&&rl) switch_set_string(r, "unimpl"); return NULL; }
