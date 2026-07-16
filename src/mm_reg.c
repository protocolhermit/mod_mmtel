#include "mm_reg.h"
#include "mm_redis.h"
#include "mm_profile.h"

/* Value under mmtel:reg:<impu> is one contact per line:
 *   contact \t gruu \t expires_epoch \t q \t call_id \n
 * ponytail: tab/newline-delimited instead of the spec's illustrative JSON — same fields,
 * no cJSON dependency, trivial strtok parse. Read-modify-write on REGISTER is not atomic
 * across concurrent re-REGISTERs for the SAME impu; registrations per user are effectively
 * serial, so accept the race (upgrade path: a Lua/redis MULTI if it ever matters). */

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
		/* ponytail: retain key with empty blob for 300s so CFNRc can distinguish
		 * "was registered, 0 live contacts" (UNREACHABLE) from "never registered" (UNKNOWN).
		 * Upgrade path: make retention TTL configurable if operators need a shorter window. */
		mm_redis_setex(key, 300, "");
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
	char cimpu[256];
	long now = (long)switch_epoch_time_now(NULL);
	long expires_abs = (expires_rel == 0) ? 0
	                 : now + (expires_rel > 0 ? expires_rel : default_expires);
	if (zstr(impu) || zstr(contact)) return;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	upsert_one(cimpu, contact, gruu, q, call_id, expires_abs);
	if (!zstr(associated)) {                    /* implicit registration set */
		char dup[1024], *tok, *save = NULL;
		switch_copy_string(dup, associated, sizeof(dup));
		/* ponytail: per-IMPU setex loop, not redis pipelining — fine for sandbox-scale sets;
		 * pipeline (mmtel.md §11) is the upgrade if implicit sets grow large. */
		for (tok = strtok_r(dup, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
			char aimpu[256];
			mm_profile_canonicalize_impu(tok, aimpu, sizeof(aimpu));
			if (strcasecmp(aimpu, cimpu)) upsert_one(aimpu, contact, gruu, q, call_id, expires_abs);
		}
	}
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_REG impu=%s contact=%s expires=%ld assoc=%s\n",
	    cimpu, contact, expires_abs, switch_str_nil(associated));
}

void mm_reg_unregister(const char *impu, const char *contact) {
	char cimpu[256], key[384];
	if (zstr(impu)) return;
	mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
	if (zstr(contact)) { reg_key(cimpu, key, sizeof(key)); mm_redis_del(key); }
	else upsert_one(cimpu, contact, NULL, NULL, NULL, 0);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_REG unregister impu=%s contact=%s\n", cimpu, switch_str_nil(contact));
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
	int n, i;
	if (zstr(impu)) { stream->write_function(stream, "-ERR usage: mmtel reg <impu>\n"); return; }
	n = mm_reg_lookup(impu, c, MM_REG_MAX_CONTACTS);
	stream->write_function(stream, "impu=%s contacts=%d dialogs=%ld\n", impu, n, mm_reg_dialog_count(impu));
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
	 * not observed firing during the S-REG spike; treat them as removals). */
	if (sub && (switch_stristr("unregister", sub) || switch_stristr("expire", sub))) {
		mm_reg_unregister(impu, contact);
		return;
	}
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
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_DLG hangup impu=%s\n", impu);
		mm_reg_dialog_decr(impu);
	}
}
