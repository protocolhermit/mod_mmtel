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

#include "mm_reg.h"
#include "mm_redis.h"
#include "mm_profile.h"
#include "mm_config.h"
#include "mm_ccbs.h"
#include <ctype.h>

/* How long a fully-deregistered IMPU's key is retained as an empty blob, so a read can tell
 * "was registered, 0 live contacts" (UNREACHABLE) from "never registered" (UNKNOWN). */
#define MM_REG_DEREG_RETAIN_S 300

/* Value under mmtel:reg:<impu> is one contact per line:
 *   contact \t gruu \t expires_epoch \t q \t call_id \n
 * ponytail: tab/newline-delimited instead of the spec's illustrative JSON — same fields,
 * no cJSON dependency, trivial strtok parse. Read-modify-write on REGISTER is not atomic
 * across concurrent re-REGISTERs for the SAME impu; registrations per user are effectively
 * serial, so accept the race (upgrade path: a Lua/redis MULTI if it ever matters). */

/* Extract bare addr-spec from a name-addr (strips display-name + angle brackets) and
 * validate it is safe for concatenation into a FreeSWITCH originate dial-string.
 * Mirrors prbt_code_safe() in mm_media.c: whitelist approach, reject on any metachar.
 * Returns 1 (safe, *out filled) or 0 (reject). */
static int contact_normalize_safe(const char *raw, char *out, size_t outlen)
{
	const char *start, *end;
	size_t n;
	if (zstr(raw)) return 0;
	/* Strip leading whitespace */
	start = raw;
	while (*start && isspace((unsigned char)*start)) start++;
	/* Name-addr: extract what's inside < > */
	{
		const char *lt = strchr(start, '<');
		if (lt) {
			const char *gt = strchr(lt + 1, '>');
			if (!gt) return 0;                     /* malformed angle-bracket */
			start = lt + 1;
			end   = gt;
		} else {
			/* Bare addr-spec: trim trailing whitespace */
			end = start + strlen(start);
			while (end > start && isspace((unsigned char)*(end - 1))) end--;
			/* Strip surrounding quotes if present */
			if (end > start && *start == '"' && *(end - 1) == '"') { start++; end--; }
		}
	}
	n = (size_t)(end - start);
	if (n == 0 || n >= outlen) return 0;
	/* Must start with a known SIP scheme */
	if (strncasecmp(start, "sip:", 4) != 0 &&
	    strncasecmp(start, "sips:", 5) != 0 &&
	    strncasecmp(start, "tel:", 4) != 0) return 0;
	/* Reject dial-string metacharacters and whitespace — any of these break the originate string */
	/* ponytail: reject-on-any is tighter than a whitelist here because SIP URIs legitimately
	 * contain '@', ':', '.', '+', '-', '=', '?', '&', '%' etc. Blacklisting only the FS
	 * metachar set is the minimum safe guard; expand if new metachar classes are found. */
	{
		static const char *bad = ",|{}[]<>\\'\"\t ";
		size_t i;
		for (i = 0; i < n; i++)
			if (strchr(bad, start[i])) return 0;
	}
	memcpy(out, start, n);
	out[n] = '\0';
	return 1;
}

static void reg_key(const char *impu, char *buf, size_t len) {
	switch_snprintf(buf, len, "%s:reg:%s", mm_redis_prefix(), impu);
}
static void dlg_key(const char *impu, char *buf, size_t len) {
	switch_snprintf(buf, len, "%s:dlg:%s", mm_redis_prefix(), impu);
}

/* Parse the stored blob into out[], dropping expired; returns live count. */
static int parse_contacts(const char *blob, mm_reg_contact_t *out, int max, long now) {
	int n = 0;
	char *dup, *line, *lsave = NULL;
	if (zstr(blob)) return 0;
	dup = strdup(blob);
	for (line = strtok_r(dup, "\n", &lsave); line && n < max; line = strtok_r(NULL, "\n", &lsave)) {
		char *f[5] = { 0 }, *p = line; int i = 0;
		/* strsep (not strtok_r): preserves empty fields for optional gruu/q/call_id */
		while (i < 5 && (f[i++] = strsep(&p, "\t")) != NULL) ;
		if (!f[2]) continue;  /* contact + gruu + epoch minimum */
		long exp = atol(f[2]);
		if (exp <= now) continue;                 /* stale: drop at read */
		memset(&out[n], 0, sizeof(out[n]));
		switch_copy_string(out[n].contact, f[0], sizeof(out[n].contact));
		switch_copy_string(out[n].gruu, f[1] ? f[1] : "", sizeof(out[n].gruu));
		out[n].expires = exp;
		switch_copy_string(out[n].q, f[3] ? f[3] : "", sizeof(out[n].q));
		switch_copy_string(out[n].call_id, f[4] ? f[4] : "", sizeof(out[n].call_id));
		n++;
	}
	free(dup);
	return n;
}

/* Serialize contacts[] into buf; returns max future expiry (for the key TTL). */
static long serialize_contacts(const mm_reg_contact_t *c, int n, char *buf, size_t len) {
	long maxexp = 0; size_t used = 0; int i;
	buf[0] = '\0';
	for (i = 0; i < n; i++) {
		used += switch_snprintf(buf + used, len - used, "%s\t%s\t%ld\t%s\t%s\n",
			c[i].contact, c[i].gruu, c[i].expires, c[i].q, c[i].call_id);
		if (c[i].expires > maxexp) maxexp = c[i].expires;
		if (used >= len - 1) break;
	}
	return maxexp;
}

static void write_set(const char *impu, mm_reg_contact_t *c, int n) {
	char key[384], buf[MM_REG_MAX_CONTACTS * 700];
	long now = (long)switch_epoch_time_now(NULL), maxexp;
	reg_key(impu, key, sizeof(key));
	if (n <= 0) {
		/* Upgrade path: make MM_REG_DEREG_RETAIN_S configurable if operators need a shorter window. */
		mm_redis_setex(key, MM_REG_DEREG_RETAIN_S, "");
		return;
	}
	maxexp = serialize_contacts(c, n, buf, sizeof(buf));
	mm_redis_setex(key, (int)(maxexp - now > 0 ? maxexp - now : 1), buf);
}

/* Load live contacts for impu into c[] (canonical key already applied by caller). */
static int load_set(const char *impu, mm_reg_contact_t *c, int max) {
	char key[384], *blob = NULL; int n = 0;
	reg_key(impu, key, sizeof(key));
	if (mm_redis_get(key, &blob) == SWITCH_STATUS_SUCCESS) {
		n = parse_contacts(blob, c, max, (long)switch_epoch_time_now(NULL));
		free(blob);
	}
	return n;
}

static void upsert_one(const char *cimpu, const char *contact, const char *gruu,
                       const char *q, const char *call_id, long expires_abs) {
	mm_reg_contact_t c[MM_REG_MAX_CONTACTS + 1];
	int n = load_set(cimpu, c, MM_REG_MAX_CONTACTS), i, found = -1;
	for (i = 0; i < n; i++) if (!strcasecmp(c[i].contact, contact)) { found = i; break; }
	if (expires_abs <= (long)switch_epoch_time_now(NULL)) {           /* remove */
		if (found >= 0) { c[found] = c[n - 1]; n--; }
	} else {
		if (found < 0) { if (n >= MM_REG_MAX_CONTACTS) return; found = n++; }
		memset(&c[found], 0, sizeof(c[found]));
		switch_copy_string(c[found].contact, contact, sizeof(c[found].contact));
		switch_copy_string(c[found].gruu, switch_str_nil(gruu), sizeof(c[found].gruu));
		switch_copy_string(c[found].q, switch_str_nil(q), sizeof(c[found].q));
		switch_copy_string(c[found].call_id, switch_str_nil(call_id), sizeof(c[found].call_id));
		c[found].expires = expires_abs;
	}
	write_set(cimpu, c, n);
}

void mm_reg_register(const char *impu, const char *contact, const char *gruu,
                     const char *q, const char *call_id, int expires_rel,
                     const char *associated, int default_expires) {
	char cimpu[256], safe_contact[512];
	long now = (long)switch_epoch_time_now(NULL);
	long expires_abs;
	if (zstr(impu) || zstr(contact)) return;
	/* Normalize and validate contact before storing — prevents name-addr breakage in
	 * the originate dial-string and blocks dial-string separator injection (I-1). */
	if (!contact_normalize_safe(contact, safe_contact, sizeof(safe_contact))) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		    "MM_REG reject impu=%s contact=%s reason=unsafe\n", impu, contact);
		return;
	}
	/* M-2: use the configured default expiry if available, fall back to the caller's hint.
	 * gen stays acquired through the CCBS/CCNR check below (a live add needs it for
	 * mm_ccbs_on_register's downstream recall origination). */
	{
		mm_cfg_gen_t *gen = mm_config_acquire();
		int cfg_expires = (gen && gen->st.reg_default_expires > 0)
		                  ? gen->st.reg_default_expires : default_expires;
		expires_abs = (expires_rel == 0) ? 0
		            : now + (expires_rel > 0 ? expires_rel : cfg_expires);
		mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
		upsert_one(cimpu, safe_contact, gruu, q, call_id, expires_abs);
		if (expires_abs > now) mm_ccbs_on_register(cimpu);   /* live add/refresh, not a removal */
		if (gen) mm_config_release(gen);
	}
	if (!zstr(associated)) {                    /* implicit registration set */
		char dup[1024], *tok, *save = NULL;
		switch_copy_string(dup, associated, sizeof(dup));
		/* ponytail: per-IMPU setex loop, not redis pipelining — fine for sandbox-scale sets;
		 * pipeline (mmtel.md §11) is the upgrade if implicit sets grow large. */
		for (tok = strtok_r(dup, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
			char aimpu[256];
			mm_profile_canonicalize_impu(tok, aimpu, sizeof(aimpu));
			if (strcasecmp(aimpu, cimpu)) upsert_one(aimpu, safe_contact, gruu, q, call_id, expires_abs);
		}
	}
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_REG impu=%s contact=%s expires=%ld assoc=%s\n",
	    cimpu, safe_contact, expires_abs, switch_str_nil(associated));
}

void mm_reg_unregister(const char *impu, const char *contact) {
	char cimpu[256], key[384], safe_contact[512];
	const char *use_contact = contact;
	if (zstr(impu)) return;
	/* Normalize a non-empty contact so it matches the stored bare URI (registered contacts
	 * are always stored normalized; an unregister must present the same key form). */
	if (!zstr(contact)) {
		if (!contact_normalize_safe(contact, safe_contact, sizeof(safe_contact))) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			    "MM_REG reject impu=%s contact=%s reason=unsafe\n", impu, contact);
			return;
		}
		use_contact = safe_contact;
	}
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	if (zstr(use_contact)) { reg_key(cimpu, key, sizeof(key)); mm_redis_del(key); }
	else upsert_one(cimpu, use_contact, NULL, NULL, NULL, 0);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_REG unregister impu=%s contact=%s\n", cimpu, switch_str_nil(use_contact));
}

int mm_reg_lookup(const char *impu, mm_reg_contact_t *out, int max) {
	char cimpu[256];
	if (zstr(impu)) return 0;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	return load_set(cimpu, out, max);
}

mm_reg_state_t mm_reg_reachability(const char *impu) {
	char cimpu[256], key[384], *blob = NULL;
	mm_reg_contact_t c[MM_REG_MAX_CONTACTS];
	int live;
	if (zstr(impu) || !mm_redis_up()) return MM_REG_UNKNOWN;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	reg_key(cimpu, key, sizeof(key));
	if (mm_redis_get(key, &blob) != SWITCH_STATUS_SUCCESS) return MM_REG_UNKNOWN;  /* no record */
	live = parse_contacts(blob, c, MM_REG_MAX_CONTACTS, (long)switch_epoch_time_now(NULL));
	free(blob);
	return live > 0 ? MM_REG_REGISTERED : MM_REG_UNREACHABLE;
}

long mm_reg_dialog_incr(const char *impu, int ttl_s) {
	char cimpu[256], key[384]; long out = -1;
	if (zstr(impu)) return -1;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	dlg_key(cimpu, key, sizeof(key));
	mm_redis_incrby(key, 1, ttl_s, &out);
	return out;
}
long mm_reg_dialog_decr(const char *impu) {
	char cimpu[256], key[384]; long out = -1;
	switch_status_t st;
	if (zstr(impu)) return -1;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	dlg_key(cimpu, key, sizeof(key));
	st = mm_redis_incrby(key, -1, 0, &out);        /* ttl 0: do not refresh TTL on call end */
	if (st != SWITCH_STATUS_SUCCESS) return -1;     /* redis error: do NOT delete the counter */
	if (out < 0) { mm_redis_del(key); out = 0; }   /* floor at 0 (counter went negative) */
	return out;
}
long mm_reg_dialog_count(const char *impu) {
	char cimpu[256], key[384], *v = NULL; long n = 0;
	if (zstr(impu)) return 0;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	dlg_key(cimpu, key, sizeof(key));
	if (mm_redis_get(key, &v) == SWITCH_STATUS_SUCCESS && v) { n = atol(v); free(v); }
	return n < 0 ? 0 : n;
}

void mm_reg_status(const char *impu, switch_stream_handle_t *stream) {
	mm_reg_contact_t c[MM_REG_MAX_CONTACTS];
	char cimpu[256];
	int n, i;
	if (zstr(impu)) { stream->write_function(stream, "-ERR usage: mmtel reg <impu>\n"); return; }
	/* Print the canonical IMPU the store is actually keyed by, not the raw argument. */
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	n = mm_reg_lookup(cimpu, c, MM_REG_MAX_CONTACTS);
	stream->write_function(stream, "impu=%s contacts=%d dialogs=%ld\n", cimpu, n, mm_reg_dialog_count(cimpu));
	for (i = 0; i < n; i++)
		stream->write_function(stream, "  contact=%s gruu=%s expires=%ld q=%s\n",
		    c[i].contact, c[i].gruu, c[i].expires, c[i].q);
}

void mm_reg_on_register(switch_event_t *event) {
	/* S-REG spike findings: headers present on sofia::register are from-user, from-host,
	 * contact, expires, call-id, Event-Subclass.
	 * P-Associated-URI is NOT copied onto the event by FreeSWITCH (S-REG spike confirmed absent),
	 * so associated is always NULL here — implicit reg sets come only via the API path.
	 * pub-gruu / temp-gruu are also absent; gruu is passed as NULL (contact != gruu). */
	const char *sub     = switch_event_get_header(event, "Event-Subclass");
	const char *aor     = switch_event_get_header(event, "from-user");
	const char *host    = switch_event_get_header(event, "from-host");
	const char *contact = switch_event_get_header(event, "contact");
	const char *expstr  = switch_event_get_header(event, "expires");
	const char *callid  = switch_event_get_header(event, "call-id");
	char impu[256];
	int expires = zstr(expstr) ? -1 : atoi(expstr);
	if (zstr(aor) || zstr(contact)) return;
	switch_snprintf(impu, sizeof(impu), "sip:%s@%s", aor, zstr(host) ? "ims.test" : host);
	/* sofia::unregister and sofia::expire assumed to carry the same header set (unverified —
	 * not observed firing during the S-REG spike; treat them as removals). Note: an event
	 * with an empty contact removes the whole IMPU's registration, not a single binding. */
	if (sub && (switch_stristr("unregister", sub) || switch_stristr("expire", sub))) {
		mm_reg_unregister(impu, contact);
		return;
	}
	/* Raw contact from sofia::register is a name-addr (e.g. "" <sip:...>); mm_reg_register
	 * normalizes it via contact_normalize_safe and owns the reg-default-expires config lookup
	 * (3600 is only the fallback it uses when no config generation is available). */
	mm_reg_register(impu, contact,
	                NULL  /* gruu: absent from event (S-REG spike) */,
	                NULL  /* q */,
	                callid, expires,
	                NULL  /* associated: P-Associated-URI absent from event (S-REG spike) */,
	                3600);
}
void mm_reg_on_hangup(switch_event_t *event) {
	const char *impu = switch_event_get_header(event, "variable_mmtel_dlg_impu");
	if (!zstr(impu)) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG,
		    "MM_DLG hangup impu=%s\n", impu);
		mm_reg_dialog_decr(impu);
	}
}
