#include "mm_anchor.h"
#include "mm_redis.h"
#include "mm_charging.h"

/* Node-local table of anchored calls. The two legs are FS sessions living in this node's
 * core RAM, so the table is inherently node-local; a Redis owner-pointer lets the cluster
 * learn which node owns each anchored IMPU (STN-SR routing is then a Kamailio-dispatcher
 * config, not code here). switch_core_hash allocates off the pool and must be destroyed. */
typedef struct {
	char access_uuid[64];
	char remote_uuid[64];
	time_t created;
} mm_anchor_ent_t;

static struct {
	switch_hash_t *tbl;              /* impu -> mm_anchor_ent_t* (pool-allocated) */
	switch_mutex_t *mx;
	switch_memory_pool_t *pool;
} g;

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
	char key[384];
	if (zstr(impu)) return;
	switch_mutex_lock(g.mx);
	if (!(e = switch_core_hash_find(g.tbl, impu))) {
		e = switch_core_alloc(g.pool, sizeof(*e));
		switch_core_hash_insert(g.tbl, impu, e);
	}
	switch_set_string(e->access_uuid, switch_str_nil(access_uuid));
	switch_set_string(e->remote_uuid, switch_str_nil(remote_uuid));
	e->created = switch_epoch_time_now(NULL);
	switch_mutex_unlock(g.mx);
	redis_key(impu, key, sizeof(key));
	mm_redis_setex(key, 3600, node_id);   /* non-fatal if redis down */
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	    "MM_ANCHOR register impu=%s a=%s b=%s node=%s\n",
	    impu, switch_str_nil(access_uuid), switch_str_nil(remote_uuid), switch_str_nil(node_id));
}

switch_status_t mm_anchor_lookup(const char *impu, char *access_uuid,
                                 char *remote_uuid, size_t len)
{
	mm_anchor_ent_t *e;
	switch_status_t st = SWITCH_STATUS_FALSE;
	if (zstr(impu)) return st;
	switch_mutex_lock(g.mx);
	if ((e = switch_core_hash_find(g.tbl, impu))) {
		switch_copy_string(access_uuid, e->access_uuid, len);
		switch_copy_string(remote_uuid, e->remote_uuid, len);
		st = SWITCH_STATUS_SUCCESS;
	}
	switch_mutex_unlock(g.mx);
	return st;
}

void mm_anchor_update_access(const char *impu, const char *new_access_uuid)
{
	mm_anchor_ent_t *e;
	if (zstr(impu)) return;
	switch_mutex_lock(g.mx);
	if ((e = switch_core_hash_find(g.tbl, impu)))
		switch_set_string(e->access_uuid, switch_str_nil(new_access_uuid));
	switch_mutex_unlock(g.mx);
}

void mm_anchor_on_hangup(switch_event_t *event)
{
	if (switch_true(switch_event_get_header(event, "variable_mmtel_anchor")))
		mm_anchor_evict(switch_event_get_header(event, "variable_mmtel_served_impu"));
}

void mm_anchor_evict(const char *impu)
{
	char key[384];
	if (zstr(impu)) return;
	switch_mutex_lock(g.mx);
	switch_core_hash_delete(g.tbl, impu);   /* entry is pool-allocated; freed at pool destroy */
	switch_mutex_unlock(g.mx);
	redis_key(impu, key, sizeof(key));
	mm_redis_del(key);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE, "MM_ANCHOR evict impu=%s\n", impu);
}

/* SRVCC handover: correlate the STN-SR leg to the live anchored call for served_impu and
 * swap the access leg to the CS-domain leg. On a hit: uuid_bridge re-INVITEs the surviving
 * remote party toward the CS-MGW media in this INVITE's SDP (S3'), then uuid_kill BYEs the
 * old 4G access leg. Returns SUCCESS when swapped; FALSE when rejected (caller responds
 * 305 if another node owns the call, 404 if no call exists). */
switch_status_t mm_anchor_srvcc(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                const char *served_impu)
{
	char access[64] = "", remote[64] = "";
	const char *new_leg = switch_core_session_get_uuid(session);
	char key[384], *owner = NULL;
	switch_stream_handle_t s1 = { 0 }, s2 = { 0 };
	(void)gen;

	if (mm_anchor_lookup(served_impu, access, remote, sizeof(access)) != SWITCH_STATUS_SUCCESS) {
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

	/* Carry the pinned charging context (Session-Id, caller, seq, used-baseline) from the old
	 * access leg onto this STN-SR leg so the party-change CCR-U continues the SAME Ro session
	 * rather than opening a new one. Must run before uuid_kill destroys the access session. */
	{
		switch_core_session_t *old = switch_core_session_locate(access);
		if (old) {
			switch_channel_t *oc = switch_core_session_get_channel(old);
			switch_channel_t *nc = switch_core_session_get_channel(session);
			const char *vars[] = { "diameter_session_id", "mmtel_caller_e164",
			                       "mmtel_cc_seq", "mmtel_used_baseline", "mmtel_charging_started" };
			size_t i;
			for (i = 0; i < sizeof(vars)/sizeof(vars[0]); i++)
				switch_channel_set_variable(nc, vars[i], switch_channel_get_variable(oc, vars[i]));
			switch_core_session_rwunlock(old);
		}
	}

	/* Re-bridge the surviving remote leg to this new STN-SR leg: remote party gets a
	 * re-INVITE toward the CS-MGW media in this INVITE's SDP (S3'). */
	SWITCH_STANDARD_STREAM(s1);
	{ char a[160]; switch_snprintf(a, sizeof(a), "%s %s", remote, new_leg);
	  switch_api_execute("uuid_bridge", a, NULL, &s1); }
	switch_safe_free(s1.data);

	/* Tear down the old 4G access leg. */
	SWITCH_STANDARD_STREAM(s2);
	switch_api_execute("uuid_kill", access, NULL, &s2);
	switch_safe_free(s2.data);

	mm_anchor_update_access(served_impu, new_leg);
	mm_charging_ccr_update(session, "srvcc");
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
	    "MM_SRVCC swap impu=%s remote=%s new_access=%s old_bye=1\n", served_impu, remote, new_leg);
	return SWITCH_STATUS_SUCCESS;
}

void mm_anchor_status(switch_stream_handle_t *stream)
{
	switch_hash_index_t *hi;
	int n = 0;
	switch_mutex_lock(g.mx);
	for (hi = switch_core_hash_first(g.tbl); hi; hi = switch_core_hash_next(&hi)) {
		const void *k; void *v; mm_anchor_ent_t *e;
		switch_core_hash_this(hi, &k, NULL, &v);
		e = (mm_anchor_ent_t *)v;
		stream->write_function(stream, "anchor impu=%s a=%s b=%s age=%lds\n",
		    (const char *)k, e->access_uuid, e->remote_uuid,
		    (long)(switch_epoch_time_now(NULL) - e->created));
		n++;
	}
	switch_mutex_unlock(g.mx);
	stream->write_function(stream, "anchors: %d\n", n);
}
