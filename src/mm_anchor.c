#include "mm_anchor.h"
#include "mm_redis.h"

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
	return p->srvcc_eligible || p->tir_active || p->tip_subscribed || p->ect_allowed;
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
