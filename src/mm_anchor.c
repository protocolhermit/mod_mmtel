#include "mm_anchor.h"
#include "mm_redis.h"
#include "mm_charging.h"

/* Node-local table of anchored calls. The two legs are FS sessions living in this node's
 * core RAM, so the table is inherently node-local; a Redis owner-pointer lets the cluster
 * learn which node owns each anchored IMPU (STN-SR routing is then a Kamailio-dispatcher
 * config, not code here). switch_core_hash allocates off the pool and must be destroyed. */

/* Up to two concurrent anchored sessions per IMPU: one active + one held (call-waiting /
 * consultation hold). Each slot is an independent {access,remote} FS-session pair. */
typedef struct {
	char access_uuid[64];
	char remote_uuid[64];
	int  held;              /* 0 = active, 1 = held */
	int  used;
	time_t created;
} mm_anchor_slot_t;

typedef struct {
	mm_anchor_slot_t slot[2];
} mm_anchor_ent_t;

/* Pick the active and held slots. active = a used, held==0 slot (newest wins on a tie);
 * held = the other used slot. Either may be NULL. */
static void pick_active_held(mm_anchor_ent_t *e, mm_anchor_slot_t **act, mm_anchor_slot_t **held)
{
	int i;
	*act = NULL; *held = NULL;
	for (i = 0; i < 2; i++) {
		mm_anchor_slot_t *s = &e->slot[i];
		if (!s->used) continue;
		if (!s->held) {
			if (!*act || s->created >= (*act)->created) { if (*act) *held = *act; *act = s; }
			else *held = s;
		} else {
			*held = s;
		}
	}
	/* both used but both marked active (no hold event yet): newest is active, other is held */
	if (!*held && e->slot[0].used && e->slot[1].used && *act) {
		mm_anchor_slot_t *other = (*act == &e->slot[0]) ? &e->slot[1] : &e->slot[0];
		*held = other;
	}
	/* A single anchored call transfers regardless of its media hold state: promote a lone
	 * held slot to active so one-call SRVCC keeps the pre-feature single-session behaviour. */
	if (!*act && *held && (e->slot[0].used + e->slot[1].used) == 1) {
		*act = *held; *held = NULL;
	}
}

static struct {
	switch_hash_t *tbl;              /* impu -> mm_anchor_ent_t* (pool-allocated) */
	switch_mutex_t *mx;
	switch_memory_pool_t *pool;
} g;

static volatile uint32_t g_srvcc_total = 0, g_srvcc_reverse = 0,
                         g_srvcc_emerg = 0, g_srvcc_alerting = 0, g_srvcc_video = 0;

void mm_anchor_counts(uint32_t *total, uint32_t *reverse, uint32_t *emerg,
                      uint32_t *alerting, uint32_t *video)
{
	if (total)    *total    = g_srvcc_total;
	if (reverse)  *reverse  = g_srvcc_reverse;
	if (emerg)    *emerg    = g_srvcc_emerg;
	if (alerting) *alerting = g_srvcc_alerting;
	if (video)    *video    = g_srvcc_video;
}

void mm_anchor_init(switch_memory_pool_t *pool)
{
	g.pool = pool;
	switch_core_hash_init(&g.tbl);
	switch_mutex_init(&g.mx, SWITCH_MUTEX_NESTED, pool);
}

void mm_anchor_shutdown(void)
{
	if (g.tbl) { switch_core_hash_destroy(&g.tbl); g.tbl = NULL; }
}

int mm_anchor_needs(mmtel_session_profile_t *p)
{
	return p->srvcc_eligible || p->tir_active || p->tip_subscribed || p->ect_allowed ||
	       p->prbt_active || p->network_ringback;
}

static void redis_key(const char *impu, char *buf, size_t len)
{
	switch_snprintf(buf, len, "%s:srvcc:active:%s", mm_redis_prefix(), impu);
}

void mm_anchor_register(const char *impu, const char *access_uuid,
                        const char *remote_uuid, const char *node_id)
{
	mm_anchor_ent_t *e;
	mm_anchor_slot_t *s = NULL;
	char key[384];
	int i, idx;
	if (zstr(impu)) return;
	switch_mutex_lock(g.mx);
	if (!(e = switch_core_hash_find(g.tbl, impu))) {
		e = switch_core_alloc(g.pool, sizeof(*e));
		switch_core_hash_insert(g.tbl, impu, e);
	}
	for (i = 0; i < 2; i++) if (!e->slot[i].used) { s = &e->slot[i]; break; }
	if (!s) {   /* cap: reuse the oldest slot */
		s = (e->slot[0].created <= e->slot[1].created) ? &e->slot[0] : &e->slot[1];
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		    "MM_ANCHOR cap impu=%s dropping-oldest\n", impu);
	}
	switch_set_string(s->access_uuid, switch_str_nil(access_uuid));
	switch_set_string(s->remote_uuid, switch_str_nil(remote_uuid));
	s->held = 0;
	s->used = 1;
	s->created = switch_epoch_time_now(NULL);
	idx = (int)(s - e->slot);
	switch_mutex_unlock(g.mx);
	redis_key(impu, key, sizeof(key));
	mm_redis_setex(key, 3600, node_id);   /* non-fatal if redis down */
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_ANCHOR register impu=%s slot%d a=%s b=%s node=%s\n",
	    impu, idx, switch_str_nil(access_uuid), switch_str_nil(remote_uuid), switch_str_nil(node_id));
}

switch_status_t mm_anchor_lookup(const char *impu, char *access_uuid,
                                 char *remote_uuid, size_t len)
{
	mm_anchor_ent_t *e;
	mm_anchor_slot_t *act, *held;
	switch_status_t st = SWITCH_STATUS_FALSE;
	if (zstr(impu)) return st;
	switch_mutex_lock(g.mx);
	if ((e = switch_core_hash_find(g.tbl, impu))) {
		pick_active_held(e, &act, &held);
		if (act) {
			switch_copy_string(access_uuid, act->access_uuid, len);
			switch_copy_string(remote_uuid, act->remote_uuid, len);
			st = SWITCH_STATUS_SUCCESS;
		}
	}
	switch_mutex_unlock(g.mx);
	return st;
}

void mm_anchor_on_hangup(switch_event_t *event)
{
	const char *impu = switch_event_get_header(event, "variable_mmtel_served_impu");
	const char *uuid = switch_event_get_header(event, "Unique-ID");
	mm_anchor_ent_t *e;
	int i, remaining = 0;
	char key[384];
	if (!switch_true(switch_event_get_header(event, "variable_mmtel_anchor")) || zstr(impu))
		return;
	switch_mutex_lock(g.mx);
	if ((e = switch_core_hash_find(g.tbl, impu))) {
		for (i = 0; i < 2; i++) {
			mm_anchor_slot_t *s = &e->slot[i];
			if (!s->used) continue;
			if (!zstr(uuid) && (!strcmp(s->access_uuid, uuid) || !strcmp(s->remote_uuid, uuid)))
				s->used = 0;   /* this call's leg hung up: free its slot */
			else
				remaining++;
		}
		if (!remaining) {
			switch_core_hash_delete(g.tbl, impu);   /* pool-allocated; freed at pool destroy */
			redis_key(impu, key, sizeof(key));
		}
	}
	switch_mutex_unlock(g.mx);
	if (e && !remaining) {
		mm_redis_del(key);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "MM_ANCHOR evict impu=%s\n", impu);
	}
}

/* CHANNEL_HOLD / CHANNEL_UNHOLD: flip the held flag on the slot whose access or remote leg is
 * this channel. Matched by UUID across all entries — robust whether the event fires on the
 * access or the remote leg, and independent of which channel carries mmtel_served_impu.
 *
 * Post-handover shared-CS-leg retrieve: when both slots point their access at the same UUID
 * (after mm_anchor_srvcc rewrites them) an UNHOLD is a call swap — bring the held remote up
 * and park the previously-active one. Lock is released before the uuid_bridge call. */
void mm_anchor_on_hold(switch_event_t *event)
{
	const char *uuid = switch_event_get_header(event, "Unique-ID");
	int held = (event->event_id == SWITCH_EVENT_CHANNEL_HOLD);
	switch_hash_index_t *hi;
	char impu[256] = "", bring_remote[64] = "", park_remote[64] = "";
	if (zstr(uuid)) return;

	switch_mutex_lock(g.mx);
	for (hi = switch_core_hash_first(g.tbl); hi; hi = switch_core_hash_next(&hi)) {
		const void *k; void *v; mm_anchor_ent_t *e;
		mm_anchor_slot_t *act, *held_s;
		switch_core_hash_this(hi, &k, NULL, &v);
		e = (mm_anchor_ent_t *)v;

		/* Shared-CS-leg retrieve: both slots point their access at this UUID (post-handover). An
		 * UNHOLD is a call swap — bring the held remote up, park the active one. */
		if (e->slot[0].used && e->slot[1].used &&
		    !strcmp(e->slot[0].access_uuid, uuid) && !strcmp(e->slot[1].access_uuid, uuid)) {
			pick_active_held(e, &act, &held_s);
			if (!held && act && held_s) {   /* UNHOLD => retrieve/swap */
				switch_copy_string(bring_remote, held_s->remote_uuid, sizeof(bring_remote));
				switch_copy_string(park_remote, act->remote_uuid, sizeof(park_remote));
				act->held = 1; held_s->held = 0;
				switch_copy_string(impu, (const char *)k, sizeof(impu));
			}
			switch_mutex_unlock(g.mx);
			goto retrieve;
		}

		/* Normal pre-handover hold: flip the matching slot's flag. */
		{ int i;
		  for (i = 0; i < 2; i++) {
			mm_anchor_slot_t *s = &e->slot[i];
			if (!s->used) continue;
			if (!strcmp(s->access_uuid, uuid) || !strcmp(s->remote_uuid, uuid)) {
				s->held = held;
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
				    "MM_ANCHOR hold impu=%s slot%d held=%d\n", (const char *)k, i, held);
				switch_mutex_unlock(g.mx);
				return;
			}
		  }
		}
	}
	switch_mutex_unlock(g.mx);
	return;

retrieve:
	if (!zstr(bring_remote) && !zstr(uuid)) {
		switch_stream_handle_t s1 = { 0 };
		char a[160];
		SWITCH_STANDARD_STREAM(s1);
		switch_snprintf(a, sizeof(a), "%s %s", bring_remote, uuid);
		switch_api_execute("uuid_bridge", a, NULL, &s1);
		switch_safe_free(s1.data);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_SRVCC retrieve impu=%s bring=%s park=%s\n", impu, bring_remote, park_remote);
	}
}

/* Full eviction of an IMPU (all slots) — used by tooling/tests. */
void mm_anchor_evict(const char *impu)
{
	char key[384];
	if (zstr(impu)) return;
	switch_mutex_lock(g.mx);
	switch_core_hash_delete(g.tbl, impu);
	switch_mutex_unlock(g.mx);
	redis_key(impu, key, sizeof(key));
	mm_redis_del(key);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "MM_ANCHOR evict impu=%s\n", impu);
}

/* Carry the pinned charging context from a dying access leg onto a surviving carrier leg so the
 * party-change CCR-U continues the SAME Ro session. Both sessions are still alive at swap time. */
static void carry_charging(const char *from_uuid, switch_core_session_t *to)
{
	switch_core_session_t *old = switch_core_session_locate(from_uuid);
	if (!old) return;
	{
		switch_channel_t *oc = switch_core_session_get_channel(old);
		switch_channel_t *nc = switch_core_session_get_channel(to);
		const char *vars[] = { "diameter_session_id", "mmtel_caller_e164",
		                       "mmtel_cc_seq", "mmtel_used_baseline", "mmtel_charging_started" };
		size_t i;
		for (i = 0; i < sizeof(vars)/sizeof(vars[0]); i++)
			switch_channel_set_variable(nc, vars[i], switch_channel_get_variable(oc, vars[i]));
	}
	switch_core_session_rwunlock(old);
}

/* SRVCC handover: transfer both the active and (if present) the held anchored session under one
 * STN-SR. Active slot: carry charging onto the CS leg, re-bridge its remote to the CS leg, BYE
 * its old PS access. Held slot: carry charging onto its surviving remote, keep the remote parked,
 * BYE its old PS access. One CCR-U per call. Zero/one-slot IMPUs keep the prior single-session
 * path byte-for-byte. Returns SUCCESS when swapped; FALSE when rejected (caller responds
 * 305 if another node owns the call, 404 if no call exists). */
switch_status_t mm_anchor_srvcc(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                const char *served_impu, const mm_srvcc_xfer_t *xfer)
{
	const char *new_leg = switch_core_session_get_uuid(session);
	const char *dirs = (xfer && xfer->dir == MM_XFER_CS_TO_PS) ? "cs2ps" : "ps2cs";
	char key[384], *owner = NULL;
	char act_access[64] = "", act_remote[64] = "", held_access[64] = "", held_remote[64] = "";
	int have_held = 0;
	mm_anchor_ent_t *e;
	mm_anchor_slot_t *act, *held;
	switch_stream_handle_t s1 = { 0 }, s2 = { 0 };
	(void)gen;

	/* Snapshot the slots under the lock, then act on the copies. */
	switch_mutex_lock(g.mx);
	e = switch_core_hash_find(g.tbl, served_impu);
	if (e) {
		pick_active_held(e, &act, &held);
		if (act) { switch_copy_string(act_access, act->access_uuid, sizeof(act_access));
		           switch_copy_string(act_remote, act->remote_uuid, sizeof(act_remote)); }
		if (held) { switch_copy_string(held_access, held->access_uuid, sizeof(held_access));
		            switch_copy_string(held_remote, held->remote_uuid, sizeof(held_remote));
		            have_held = 1; }
	}
	switch_mutex_unlock(g.mx);

	if (zstr(act_access)) {   /* no live anchored call on this node */
		redis_key(served_impu, key, sizeof(key));
		if (mm_redis_get(key, &owner) == SWITCH_STATUS_SUCCESS && !zstr(owner)) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			    "MM_SRVCC reject reason=wrong-node impu=%s owner=%s\n", served_impu, owner);
			switch_safe_free(owner);
			return SWITCH_STATUS_FALSE;   /* caller answers 305 */
		}
		switch_safe_free(owner);
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
		    "MM_SRVCC reject reason=no-call impu=%s\n", served_impu);
		return SWITCH_STATUS_FALSE;       /* caller answers 404 */
	}

	/* ACTIVE call: carry its charging onto the STN-SR (CS) leg, re-bridge its remote to the CS
	 * leg (re-INVITE toward the CS-MGW media in this INVITE's SDP), then BYE its old PS access. */
	carry_charging(act_access, session);
	SWITCH_STANDARD_STREAM(s1);
	{ char a[160]; switch_snprintf(a, sizeof(a), "%s %s", act_remote, new_leg);
	  switch_api_execute("uuid_bridge", a, NULL, &s1); }
	switch_safe_free(s1.data);
	SWITCH_STANDARD_STREAM(s2);
	switch_api_execute("uuid_kill", act_access, NULL, &s2);
	switch_safe_free(s2.data);

	/* HELD call: carry its charging onto its SURVIVING remote leg (the CS leg already holds the
	 * active call's Session-Id), keep that remote parked (no re-bridge), BYE its old PS access. */
	if (have_held) {
		switch_core_session_t *hr = switch_core_session_locate(held_remote);
		if (hr) { carry_charging(held_access, hr);
		          mm_charging_ccr_update(hr, "srvcc-held");
		          switch_core_session_rwunlock(hr); }
		{ switch_stream_handle_t s3 = { 0 }; SWITCH_STANDARD_STREAM(s3);
		  switch_api_execute("uuid_kill", held_access, NULL, &s3);
		  switch_safe_free(s3.data); }
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
		    "MM_SRVCC held-anchor impu=%s remote=%s parked=1\n", served_impu, held_remote);
	}

	/* Point both slots' access at the shared CS leg; the active slot stays active, held stays held. */
	switch_mutex_lock(g.mx);
	if ((e = switch_core_hash_find(g.tbl, served_impu))) {
		int i;
		for (i = 0; i < 2; i++) if (e->slot[i].used) switch_set_string(e->slot[i].access_uuid, new_leg);
	}
	switch_mutex_unlock(g.mx);

	mm_charging_ccr_update(session, "srvcc");   /* active call, on the CS leg */
	g_srvcc_total++;
	if (xfer && xfer->dir == MM_XFER_CS_TO_PS) g_srvcc_reverse++;
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
	    "MM_SRVCC swap impu=%s remote=%s new_access=%s sessions=%d old_bye=%d dir=%s\n",
	    served_impu, act_remote, new_leg, have_held ? 2 : 1, have_held ? 2 : 1, dirs);
	return SWITCH_STATUS_SUCCESS;
}

void mm_anchor_status(switch_stream_handle_t *stream)
{
	switch_hash_index_t *hi;
	int n = 0;
	time_t now = switch_epoch_time_now(NULL);
	switch_mutex_lock(g.mx);
	for (hi = switch_core_hash_first(g.tbl); hi; hi = switch_core_hash_next(&hi)) {
		const void *k; void *v; mm_anchor_ent_t *e; int i;
		switch_core_hash_this(hi, &k, NULL, &v);
		e = (mm_anchor_ent_t *)v;
		for (i = 0; i < 2; i++) {
			mm_anchor_slot_t *s = &e->slot[i];
			if (!s->used) continue;
			stream->write_function(stream, "anchor impu=%s slot%d a=%s b=%s %s age=%lds\n",
			    (const char *)k, i, s->access_uuid, s->remote_uuid,
			    s->held ? "held" : "active", (long)(now - s->created));
			n++;
		}
	}
	switch_mutex_unlock(g.mx);
	stream->write_function(stream, "anchors: %d\n", n);
}
