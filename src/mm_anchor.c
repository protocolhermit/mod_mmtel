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
	int  provisional;       /* early-dialog (alerting) anchor; not yet answered */
	int  emergency;         /* EATF: emergency-classified call (Task 5) */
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

int mm_anchor_needs(mmtel_session_profile_t *p, int atcf_anchored)
{
	/* mod_atcf already anchors this call's access leg and owns its SRVCC handover locally
	 * when atcf_anchored is set (design spec 2026-07-28, I1 mutual exclusion) -- suppress
	 * only the SRVCC reason, not the whole gate: ECT/TIR/TIP/PRBT/ringback still need this
	 * B2BUA regardless of who owns access-transfer. */
	return (p->srvcc_eligible && !atcf_anchored) || p->tir_active || p->tip_subscribed ||
	       p->ect_allowed || p->prbt_active || p->network_ringback || p->cat_active;
}

static void redis_key(const char *impu, char *buf, size_t len)
{
	switch_snprintf(buf, len, "%s:srvcc:active:%s", mm_redis_prefix(), impu);
}

void mm_anchor_register(const char *impu, const char *access_uuid,
                        const char *remote_uuid, const char *node_id,
                        int provisional, int emergency)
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
	/* Idempotent: a slot already holding this exact access+remote pair (e.g. the provisional
	 * slot registered at CHANNEL_PROGRESS) is updated in place, not duplicated. */
	for (i = 0; i < 2; i++)
		if (e->slot[i].used &&
		    !strcmp(e->slot[i].access_uuid, switch_str_nil(access_uuid)) &&
		    !strcmp(e->slot[i].remote_uuid, switch_str_nil(remote_uuid))) { s = &e->slot[i]; break; }
	if (!s) for (i = 0; i < 2; i++) if (!e->slot[i].used) { s = &e->slot[i]; break; }
	if (!s) {   /* cap: reuse the oldest slot */
		s = (e->slot[0].created <= e->slot[1].created) ? &e->slot[0] : &e->slot[1];
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		    "MM_ANCHOR cap impu=%s dropping-oldest\n", impu);
	}
	switch_set_string(s->access_uuid, switch_str_nil(access_uuid));
	switch_set_string(s->remote_uuid, switch_str_nil(remote_uuid));
	s->held = 0;
	s->provisional = provisional;
	s->emergency = emergency;
	s->used = 1;
	s->created = switch_epoch_time_now(NULL);
	idx = (int)(s - e->slot);
	switch_mutex_unlock(g.mx);
	redis_key(impu, key, sizeof(key));
	mm_redis_setex(key, 3600, node_id);   /* non-fatal if redis down */
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_ANCHOR register impu=%s slot%d a=%s b=%s node=%s prov=%d emerg=%d\n",
	    impu, idx, switch_str_nil(access_uuid), switch_str_nil(remote_uuid),
	    switch_str_nil(node_id), provisional, emergency);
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
			switch_safe_free(hi);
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
				switch_safe_free(hi);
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

/* CHANNEL_PROGRESS[_MEDIA]: register a PROVISIONAL anchor for an anchored call still ringing, so
 * an STN-SR that arrives before answer (alerting-phase SRVCC) can find and swap it. Cleared to
 * non-provisional by the idempotent answer-time register on the same access+remote pair.
 *
 * Verified empirically (mmtel sandbox, blocking switch_ivr_originate flow used by mm_services_route):
 * the served UE's own a-leg does NOT have Other-Leg-Unique-ID populated at CHANNEL_PROGRESS time —
 * FreeSWITCH only bonds that pointer at bridge/answer. But the ORIGINATED b-leg's own
 * CHANNEL_PROGRESS DOES carry Other-Leg-Unique-ID pointing back at the a-leg, well before answer.
 * Since mmtel_anchor/mmtel_served_impu/mmtel_node_id are set only on the a-leg's channel (by
 * mmtel_inbound_function), the b-leg's event headers never carry them either. So: try the native
 * (single-event) path first; if that misses, locate the OTHER leg via Other-Leg-Unique-ID and read
 * the anchor vars directly off its channel — this is exactly the b-leg-progress case observed. */
void mm_anchor_on_progress(switch_event_t *event)
{
	const char *impu   = switch_event_get_header(event, "variable_mmtel_served_impu");
	const char *access = switch_event_get_header(event, "Unique-ID");
	const char *remote = switch_event_get_header(event, "Other-Leg-Unique-ID");
	const char *node   = switch_event_get_header(event, "variable_mmtel_node_id");
	int emerg = switch_true(switch_event_get_header(event, "variable_mmtel_emerg_anchor"));

	if (switch_true(switch_event_get_header(event, "variable_mmtel_anchor")) &&
	    !zstr(impu) && !zstr(access) && !zstr(remote)) {
		mm_anchor_register(impu, access, remote, zstr(node) ? "" : node, 1 /*provisional*/, emerg);
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		    "MM_ANCHOR provisional impu=%s a=%s b=%s\n", impu, access, remote);
		return;
	}

	if (!zstr(access) && !zstr(remote)) {
		switch_core_session_t *peer_sess = switch_core_session_locate(remote);
		if (peer_sess) {
			switch_channel_t *pc = switch_core_session_get_channel(peer_sess);
			if (switch_true(switch_channel_get_variable(pc, "mmtel_anchor"))) {
				char impu_buf[256], node_buf[128];
				int emerg2 = switch_true(switch_channel_get_variable(pc, "mmtel_emerg_anchor"));
				/* copy strings out before unlocking the session (string discipline) */
				switch_set_string(impu_buf, switch_str_nil(switch_channel_get_variable(pc, "mmtel_served_impu")));
				switch_set_string(node_buf, switch_str_nil(switch_channel_get_variable(pc, "mmtel_node_id")));
				switch_core_session_rwunlock(peer_sess);
				if (!zstr(impu_buf)) {
					/* remote (Other-Leg-Unique-ID) is the served UE's own a-leg -> access_uuid;
					 * access (this event's Unique-ID) is the network-side b-leg -> remote_uuid. */
					mm_anchor_register(impu_buf, remote, access, node_buf, 1 /*provisional*/, emerg2);
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
					    "MM_ANCHOR provisional impu=%s a=%s b=%s\n", impu_buf, remote, access);
				}
				return;
			}
			switch_core_session_rwunlock(peer_sess);
		}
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

/* EATF correlation fallback: an E-STN-SR may lack C-MSISDN in PAI. If exactly one anchored IMPU
 * has an emergency slot, return its IMPU (copied). Returns 1 on a unique match, else 0.
 * ponytail: O(n) full-table scan under lock; fine while anchored IMPUs per node stay in the
 * tens/hundreds, revisit if that assumption changes. */
static int lone_emergency_impu(char *out, size_t len)
{
	switch_hash_index_t *hi;
	int matches = 0;
	switch_mutex_lock(g.mx);
	for (hi = switch_core_hash_first(g.tbl); hi; hi = switch_core_hash_next(&hi)) {
		const void *k; void *v; mm_anchor_ent_t *e; int i, is_emerg = 0;
		switch_core_hash_this(hi, &k, NULL, &v);
		e = (mm_anchor_ent_t *)v;
		for (i = 0; i < 2; i++) if (e->slot[i].used && e->slot[i].emergency) is_emerg = 1;
		if (is_emerg) { matches++; switch_copy_string(out, (const char *)k, len); }
	}
	switch_mutex_unlock(g.mx);
	return matches == 1;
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
	char impu_buf[256];
	int have_held = 0, act_prov = 0;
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
		           switch_copy_string(act_remote, act->remote_uuid, sizeof(act_remote));
		           act_prov = act->provisional; }
		if (held) { switch_copy_string(held_access, held->access_uuid, sizeof(held_access));
		            switch_copy_string(held_remote, held->remote_uuid, sizeof(held_remote));
		            have_held = 1; }
	}
	switch_mutex_unlock(g.mx);

	/* EATF correlation fallback: E-STN-SR PAI lacked a usable C-MSISDN (no direct match). If this
	 * is an emergency transfer and exactly one anchored IMPU is emergency-flagged, adopt it. */
	if (zstr(act_access) && xfer && xfer->emergency && lone_emergency_impu(impu_buf, sizeof(impu_buf))) {
		served_impu = impu_buf;
		switch_mutex_lock(g.mx);
		e = switch_core_hash_find(g.tbl, served_impu);
		if (e) {
			pick_active_held(e, &act, &held);
			if (act) { switch_copy_string(act_access, act->access_uuid, sizeof(act_access));
			           switch_copy_string(act_remote, act->remote_uuid, sizeof(act_remote));
			           act_prov = act->provisional; }
			if (held) { switch_copy_string(held_access, held->access_uuid, sizeof(held_access));
			            switch_copy_string(held_remote, held->remote_uuid, sizeof(held_remote));
			            have_held = 1; }
		}
		switch_mutex_unlock(g.mx);
	}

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

	{   /* vSRVCC: was the anchored call carrying video? (media survives the re-bridge renegotiation
	     * automatically; if the CS side answers audio-only the video m-line drops to port 0.) */
		switch_core_session_t *rs = switch_core_session_locate(act_remote);
		if (rs) {
			if (switch_channel_test_flag(switch_core_session_get_channel(rs), CF_VIDEO)) {
				g_srvcc_video++;
				switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
				    "MM_SRVCC video impu=%s remote=%s\n", served_impu, act_remote);
			}
			switch_core_session_rwunlock(rs);
		}
	}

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

	/* Point both slots' access at the shared CS leg; the active slot stays active, held stays held.
	 * Also clear provisional since the call is now on the CS leg (no longer an early dialog). */
	switch_mutex_lock(g.mx);
	if ((e = switch_core_hash_find(g.tbl, served_impu))) {
		int i;
		for (i = 0; i < 2; i++) if (e->slot[i].used) {
			switch_set_string(e->slot[i].access_uuid, new_leg);
			e->slot[i].provisional = 0;
		}
	}
	switch_mutex_unlock(g.mx);

	mm_charging_ccr_update(session, "srvcc");   /* active call, on the CS leg */
	g_srvcc_total++;
	if (xfer && xfer->dir == MM_XFER_CS_TO_PS) g_srvcc_reverse++;
	if (act_prov) g_srvcc_alerting++;
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
	    "MM_SRVCC swap impu=%s remote=%s new_access=%s sessions=%d old_bye=%d dir=%s\n",
	    served_impu, act_remote, new_leg, have_held ? 2 : 1, have_held ? 2 : 1, dirs);
	if (xfer && xfer->emergency) {
		g_srvcc_emerg++;
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
		    "MM_SRVCC eatf impu=%s\n", served_impu);
	}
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
			stream->write_function(stream, "anchor impu=%s slot%d a=%s b=%s %s%s age=%lds\n",
			    (const char *)k, i, s->access_uuid, s->remote_uuid,
			    s->held ? "held" : "active", s->provisional ? " provisional" : "",
			    (long)(now - s->created));
			n++;
		}
	}
	switch_mutex_unlock(g.mx);
	stream->write_function(stream, "anchors: %d\n", n);
}
