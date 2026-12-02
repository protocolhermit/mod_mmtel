/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
 * Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "mm_stir.h"
#include <switch_json.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/bn.h>
#include <openssl/sha.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

static uint32_t g_signed = 0, g_pass = 0, g_fail = 0, g_spam = 0;

void mm_stir_counts(uint32_t *s, uint32_t *p, uint32_t *f, uint32_t *sp)
{
	/* ponytail: reformatted from one-liner to silence -Wmisleading-indentation */
	if (s)  *s  = g_signed;
	if (p)  *p  = g_pass;
	if (f)  *f  = g_fail;
	if (sp) *sp = g_spam;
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

/* Helper: set reason via switch_copy_string (avoids sizeof(ptr)=8 trap with switch_set_string). */
#define SET_REASON(dst, dstlen, str) \
	do { if ((dst) && (dstlen)) switch_copy_string((dst), (str), (dstlen)); } while(0)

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

/* base64url-decode into out; returns byte length or -1.
 * switch_b64_decode appends a NUL and returns (bytes+1) — subtract 1 for the real count.
 * outlen must be at least (expected_bytes + 1) to accommodate the trailing NUL. */
static int b64url_decode(const char *in, unsigned char *out, size_t outlen)
{
	char tmp[4096]; size_t n = strlen(in), i, pad; switch_size_t r;
	if (n + 4 >= sizeof(tmp)) return -1;
	for (i = 0; i < n; i++) { char c = in[i]; tmp[i] = (c == '-') ? '+' : (c == '_') ? '/' : c; }
	pad = (4 - (n % 4)) % 4;
	for (i = 0; i < pad; i++) tmp[n + i] = '=';
	tmp[n + pad] = '\0';
	r = switch_b64_decode(tmp, (char *)out, outlen);
	return r > 0 ? (int)(r - 1) : -1;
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
static int ecdsa_jose_to_der(const unsigned char *jose, unsigned char **der)
{
	ECDSA_SIG *sig = ECDSA_SIG_new();
	BIGNUM *r = BN_bin2bn(jose, 32, NULL), *s = BN_bin2bn(jose + 32, 32, NULL);
	int len;
	if (!sig || !r || !s) { if (sig) ECDSA_SIG_free(sig); if (r) BN_free(r); if (s) BN_free(s); return -1; }
	ECDSA_SIG_set0(sig, r, s);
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
	unsigned char *der = NULL, jose[64];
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

EVP_PKEY *mm_stir_cert_resolve(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *x5u,
                               char *reason_out, size_t reasonlen)
{
	mm_stir_cfg_t *st = &gen->stir;
	char key[320]; char *pem = NULL; int i; X509 *leaf = NULL; EVP_PKEY *pub = NULL;
	(void)redis;

	if (!strcasecmp(st->mode, "external"))
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO,
			"MM_STIR cert mode=external not-configured x5u=%s\n", x5u);   /* stub: fall through to local */

	/* 1. Redis cache (read-through) — ONLY when a trust store exists to chain-validate the result
	 *    (step 3). Without an anchor a cached cert is attacker-influenceable (Redis write) and
	 *    cannot be validated, so skip the cache entirely and trust only operator-pinned <cert>s. */
	switch_snprintf(key, sizeof(key), "%s:stir:cert:%s", mm_redis_prefix(), x5u);
	if (st->vs_store && mm_redis_get(key, &pem) == SWITCH_STATUS_SUCCESS && !zstr(pem)) {
		BIO *b = BIO_new_mem_buf(pem, -1);
		leaf = PEM_read_bio_X509(b, NULL, NULL, NULL);
		BIO_free(b);
	}
	switch_safe_free(pem);

	/* 2. Operator-pinned static map. */
	if (!leaf) {
		for (i = 0; i < st->vs_cert_count; i++) {
			if (!strcmp(st->vs_certs[i].x5u, x5u)) {
				leaf = X509_dup(st->vs_certs[i].cert);
				break;
			}
		}
	}
	if (!leaf) {
		SET_REASON(reason_out, reasonlen, "no-cert");
		return NULL;
	}

	/* 3. Chain-validate to a trusted root (skip only if no store configured). */
	if (st->vs_store) {
		X509_STORE_CTX *ctx = X509_STORE_CTX_new();
		int ok = 0;
		if (ctx && X509_STORE_CTX_init(ctx, st->vs_store, leaf, NULL) == 1)
			ok = (X509_verify_cert(ctx) == 1);
		if (ctx) X509_STORE_CTX_free(ctx);
		if (!ok) {
			X509_free(leaf);
			SET_REASON(reason_out, reasonlen, "no-cert");
			return NULL;
		}
	}

	/* 4. Cache the validated PEM and return the public key. Only cache when a trust store gates
	 *    reads (step 1) — otherwise the cache is never consulted and would only be a poison target. */
	if (st->vs_store) {
		BIO *b = BIO_new(BIO_s_mem()); char *data = NULL; long len;
		if (b && PEM_write_bio_X509(b, leaf)) {
			len = BIO_get_mem_data(b, &data);
			if (len > 0 && data) {
				char *z = malloc((size_t)len + 1);
				if (z) { memcpy(z, data, len); z[len] = '\0'; mm_redis_setex(key, st->cert_cache_ttl, z); free(z); }
			}
		}
		if (b) BIO_free(b);
	}
	pub = X509_get_pubkey(leaf);   /* referenced */
	X509_free(leaf);
	return pub;
}

mm_stir_verstat_t mm_stir_verify(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *identity,
                                 const char *dest_tn, char *attest_out, size_t attestlen,
                                 char *reason_out, size_t reasonlen)
{
	char work[3072]; char *seg1, *seg2, *seg3, *semi, *x5u = NULL;
	/* sig buf is 65: switch_b64_decode writes (decoded_bytes+1) including a NUL terminator */
	char hdr_json[1024], claim_json[2048]; unsigned char sig[65], input[2048];
	char dd[64]; unsigned char *der = NULL; int derlen;
	cJSON *hj = NULL, *cj = NULL, *node; EVP_PKEY *pub = NULL; EVP_MD_CTX *md = NULL;
	mm_stir_verstat_t vs = MM_STIR_VS_FAILED;
	if (attest_out && attestlen) *attest_out = '\0';
	if (reason_out && reasonlen) *reason_out = '\0';

	if (zstr(identity) || !strcmp(identity, "-")) {
		SET_REASON(reason_out, reasonlen, "no-identity");
		return MM_STIR_VS_NONE;
	}
	switch_copy_string(work, identity, sizeof(work));

	/* strip params after the first ';' (info=<x5u>;alg=…;ppt=…), capture x5u.
	 * Also validate ppt=shaken in the params (RFC 8226 §5 requirement). */
	if ((semi = strchr(work, ';'))) {
		char *params = semi + 1;
		char *info = strstr(params, "info=<");
		char *ppt_p = strstr(params, "ppt=");
		if (info) { x5u = info + 6; char *gt = strchr(x5u, '>'); if (gt) *gt = '\0'; }
		if (!ppt_p || strncmp(ppt_p + 4, "shaken", 6) != 0) {
			SET_REASON(reason_out, reasonlen, "bad-ppt");   /* ppt param mismatch, not a signature failure */
			return MM_STIR_VS_FAILED;
		}
		*semi = '\0';
	}
	/* split JWS h.c.s */
	seg1 = work;
	seg2 = strchr(seg1, '.');
	if (!seg2) { SET_REASON(reason_out, reasonlen, "bad-ppt"); return MM_STIR_VS_FAILED; }
	*seg2++ = '\0';
	seg3 = strchr(seg2, '.');
	if (!seg3) { SET_REASON(reason_out, reasonlen, "bad-ppt"); return MM_STIR_VS_FAILED; }
	*seg3++ = '\0';

	{
		int hl = b64url_decode(seg1, (unsigned char *)hdr_json, sizeof(hdr_json) - 1);
		if (hl < 0) { SET_REASON(reason_out, reasonlen, "bad-ppt"); return MM_STIR_VS_FAILED; }
		hdr_json[hl] = '\0';
	}
	{
		int cl = b64url_decode(seg2, (unsigned char *)claim_json, sizeof(claim_json) - 1);
		if (cl < 0) { SET_REASON(reason_out, reasonlen, "bad-ppt"); return MM_STIR_VS_FAILED; }
		claim_json[cl] = '\0';
	}
	if (b64url_decode(seg3, sig, sizeof(sig)) != 64) {
		SET_REASON(reason_out, reasonlen, "bad-sig");
		return MM_STIR_VS_FAILED;
	}

	hj = cJSON_Parse(hdr_json); cj = cJSON_Parse(claim_json);
	if (!hj || !cj) { SET_REASON(reason_out, reasonlen, "bad-ppt"); goto done; }

	node = cJSON_GetObjectItem(hj, "ppt");
	if (!node || !node->valuestring || strcmp(node->valuestring, "shaken")) {
		SET_REASON(reason_out, reasonlen, "bad-ppt"); goto done;
	}
	node = cJSON_GetObjectItem(hj, "alg");
	if (!node || !node->valuestring || strcmp(node->valuestring, "ES256")) {
		SET_REASON(reason_out, reasonlen, "bad-ppt"); goto done;
	}
	node = cJSON_GetObjectItem(hj, "x5u");
	if (node && node->valuestring && !x5u) x5u = node->valuestring;

	if (!x5u || !(pub = mm_stir_cert_resolve(gen, redis, x5u, reason_out, reasonlen))) {
		if (reason_out && reasonlen && zstr(reason_out)) SET_REASON(reason_out, reasonlen, "no-cert");
		goto done;
	}

	/* signature verify over "seg1.seg2" */
	switch_snprintf((char *)input, sizeof(input), "%s.%s", seg1, seg2);
	if ((derlen = ecdsa_jose_to_der(sig, &der)) <= 0) {
		SET_REASON(reason_out, reasonlen, "bad-sig"); goto done;
	}
	md = EVP_MD_CTX_new();
	if (!md || EVP_DigestVerifyInit(md, NULL, EVP_sha256(), NULL, pub) != 1 ||
	    EVP_DigestVerify(md, der, (size_t)derlen, input, strlen((char *)input)) != 1) {
		SET_REASON(reason_out, reasonlen, "bad-sig");
		goto done;
	}

	/* semantic checks */
	{
		cJSON *iat = cJSON_GetObjectItem(cj, "iat");
		long now = (long)switch_epoch_time_now(NULL), age;
		if (!iat) { SET_REASON(reason_out, reasonlen, "stale"); goto done; }
		age = now - (long)iat->valuedouble;
		if (age > gen->stir.vs_iat_freshness || age < -5) {
			SET_REASON(reason_out, reasonlen, "stale"); goto done;
		}
	}
	{
		cJSON *dest = cJSON_GetObjectItem(cj, "dest"), *tnarr, *tn0, *orig, *otn;
		int match = 0;
		stir_digits(dd, sizeof(dd), dest_tn);
		tnarr = dest ? cJSON_GetObjectItem(dest, "tn") : NULL;
		if (tnarr && (tn0 = cJSON_GetArrayItem(tnarr, 0)) && tn0->valuestring && !strcmp(tn0->valuestring, dd)) match = 1;
		orig = cJSON_GetObjectItem(cj, "orig"); otn = orig ? cJSON_GetObjectItem(orig, "tn") : NULL;
		if (!match || !otn || !otn->valuestring || zstr(otn->valuestring)) {
			SET_REASON(reason_out, reasonlen, "tn-mismatch"); goto done;
		}
	}
	{
		cJSON *at = cJSON_GetObjectItem(cj, "attest");
		if (at && at->valuestring && attest_out) switch_copy_string(attest_out, at->valuestring, attestlen);
	}
	SET_REASON(reason_out, reasonlen, "ok");
	vs = MM_STIR_VS_PASSED;

done:
	if (vs == MM_STIR_VS_PASSED) g_pass++; else if (vs == MM_STIR_VS_FAILED) g_fail++;
	if (pub) EVP_PKEY_free(pub);
	if (der) OPENSSL_free(der);
	if (md) EVP_MD_CTX_free(md);
	if (hj) cJSON_Delete(hj);
	if (cj) cJSON_Delete(cj);
	return vs;
}

int mm_stir_spam_check(mm_cfg_gen_t *gen, mm_redis_t *redis, const char *caller_tn, int *score_out)
{
	mm_stir_cfg_t *st = &gen->stir;
	char key[320]; char *val = NULL; int score = 0;
	(void)redis;
	if (score_out) *score_out = 0;
	if (!st->spam_configured || zstr(caller_tn)) return 0;
	switch_snprintf(key, sizeof(key), "%s:spam:%s", mm_redis_prefix(), caller_tn);
	if (mm_redis_get(key, &val) == SWITCH_STATUS_SUCCESS && !zstr(val))
		score = atoi(val);
	switch_safe_free(val);   /* safe on NULL; frees on all paths */
	if (score_out) *score_out = score;
	if (score >= st->spam_threshold) { g_spam++; return 1; }
	return 0;
}
