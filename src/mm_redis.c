#include "mm_redis.h"
#include <hiredis/hiredis.h>

#define MM_REDIS_MAX_POOL 32

static struct {
	char host[64];
	int port;
	int timeout_ms;
	int pool_size;
	char prefix[32];
	char endpoint[80];
	redisContext *conns[MM_REDIS_MAX_POOL];
	int in_use[MM_REDIS_MAX_POOL];
	switch_mutex_t *mutex;
	int up;            /* last-op health, drives the status line + warn-on-transition */
	mm_redis_ha_cfg_t ha;   /* cluster/DR config; ha.cluster==0 => SP1 single-endpoint */
} R;

static redisContext *rconnect(void)
{
	struct timeval tv = { R.timeout_ms / 1000, (R.timeout_ms % 1000) * 1000 };
	redisContext *c = redisConnectWithTimeout(R.host, R.port, tv);
	if (!c || c->err) {
		if (c) redisFree(c);
		return NULL;
	}
	redisSetTimeout(c, tv);
	return c;
}

static void set_up(int up)
{
	switch_mutex_lock(R.mutex);
	if (R.up != up) {
		switch_log_printf(SWITCH_CHANNEL_LOG, up ? SWITCH_LOG_NOTICE : SWITCH_LOG_WARNING,
						  "mmtel: redis %s (%s)\n", up ? "connected" : "DOWN", R.endpoint);
	}
	R.up = up;
	switch_mutex_unlock(R.mutex);
}

/* slot index or -1; on success *out holds a live connection */
static int acquire(redisContext **out)
{
	int i, tried_connect = 0;
	switch_mutex_lock(R.mutex);
	for (i = 0; i < R.pool_size; i++) {
		if (R.in_use[i]) continue;
		R.in_use[i] = 1;
		switch_mutex_unlock(R.mutex);
		if (!R.conns[i]) { tried_connect = 1; R.conns[i] = rconnect(); }
		if (R.conns[i]) {
			*out = R.conns[i];
			return i;
		}
		/* this slot's connect failed; free it and try the next free slot */
		switch_mutex_lock(R.mutex);
		R.in_use[i] = 0;
	}
	switch_mutex_unlock(R.mutex);
	/* only a real connect failure means down; all-busy just means this op skips the cache */
	if (tried_connect) set_up(0);
	return -1;
}

static void release(int slot, int broken)
{
	switch_mutex_lock(R.mutex);
	if (broken && R.conns[slot]) {
		redisFree(R.conns[slot]);
		R.conns[slot] = NULL;
	}
	R.in_use[slot] = 0;
	switch_mutex_unlock(R.mutex);
}

switch_status_t mm_redis_init(switch_memory_pool_t *pool, const char *host, int port,
							  int timeout_ms, int pool_size, const char *key_prefix,
							  const mm_redis_ha_cfg_t *ha)
{
	memset(&R, 0, sizeof(R));
	if (ha) R.ha = *ha;
	switch_snprintf(R.host, sizeof(R.host), "%s", host);
	R.port = port;
	R.timeout_ms = timeout_ms > 0 ? timeout_ms : 100;
	R.pool_size = pool_size > 0 && pool_size <= MM_REDIS_MAX_POOL ? pool_size : 8;
	switch_snprintf(R.prefix, sizeof(R.prefix), "%s", key_prefix);
	switch_snprintf(R.endpoint, sizeof(R.endpoint), "%s:%d", R.host, R.port);
	switch_mutex_init(&R.mutex, SWITCH_MUTEX_NESTED, pool);
	R.up = -1;                     /* first set_up() always logs */
	{
		redisContext *c = NULL;
		int slot = acquire(&c);
		if (slot >= 0) {
			redisReply *rep = redisCommand(c, "PING");
			set_up(rep != NULL);
			if (rep) freeReplyObject(rep);
			release(slot, rep == NULL);
		}
	}
	return SWITCH_STATUS_SUCCESS;  /* redis down is non-fatal by design */
}

void mm_redis_shutdown(void)
{
	int i;
	for (i = 0; i < MM_REDIS_MAX_POOL; i++) {
		if (R.conns[i]) { redisFree(R.conns[i]); R.conns[i] = NULL; }
	}
}

switch_status_t mm_redis_get(const char *key, char **out_val)
{
	redisContext *c = NULL;
	redisReply *rep;
	int slot = acquire(&c);
	switch_status_t st;

	*out_val = NULL;
	if (slot < 0) return SWITCH_STATUS_FALSE;
	rep = redisCommand(c, "GET %s", key);
	if (!rep) { release(slot, 1); set_up(0); return SWITCH_STATUS_FALSE; }
	if (rep->type == REDIS_REPLY_STRING) {
		*out_val = malloc(rep->len + 1);
		memcpy(*out_val, rep->str, rep->len);
		(*out_val)[rep->len] = '\0';
		st = SWITCH_STATUS_SUCCESS;
	} else if (rep->type == REDIS_REPLY_NIL) {
		st = SWITCH_STATUS_NOTFOUND;
	} else {
		st = SWITCH_STATUS_FALSE;
	}
	freeReplyObject(rep);
	release(slot, 0);
	set_up(1);
	return st;
}

switch_status_t mm_redis_setex(const char *key, int ttl_s, const char *val)
{
	redisContext *c = NULL;
	redisReply *rep;
	int slot = acquire(&c);

	if (slot < 0) return SWITCH_STATUS_FALSE;
	if (ttl_s > 0) rep = redisCommand(c, "SETEX %s %d %b", key, ttl_s, val, strlen(val));
	else rep = redisCommand(c, "SET %s %b", key, val, strlen(val));
	if (!rep) { release(slot, 1); set_up(0); return SWITCH_STATUS_FALSE; }
	freeReplyObject(rep);
	release(slot, 0);
	set_up(1);
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_redis_del(const char *key)
{
	redisContext *c = NULL;
	redisReply *rep;
	int slot = acquire(&c);

	if (slot < 0) return SWITCH_STATUS_FALSE;
	rep = redisCommand(c, "DEL %s", key);
	if (!rep) { release(slot, 1); set_up(0); return SWITCH_STATUS_FALSE; }
	freeReplyObject(rep);
	release(slot, 0);
	set_up(1);
	return SWITCH_STATUS_SUCCESS;
}

int mm_redis_scan_del(const char *pattern)
{
	redisContext *c = NULL;
	int slot = acquire(&c);
	long long cursor = 0;
	int deleted = 0;

	if (slot < 0) return -1;
	do {
		redisReply *rep = redisCommand(c, "SCAN %lld MATCH %s COUNT 500", cursor, pattern);
		size_t i;
		if (!rep || rep->type != REDIS_REPLY_ARRAY || rep->elements != 2) {
			if (rep) freeReplyObject(rep);
			release(slot, 1);
			set_up(0);
			return -1;
		}
		cursor = (rep->element[0]->type == REDIS_REPLY_STRING && rep->element[0]->str)
		         ? strtoll(rep->element[0]->str, NULL, 10) : 0;
		for (i = 0; i < rep->element[1]->elements; i++) {
			redisReply *e = rep->element[1]->element[i];
			redisReply *d;
			if (e->type != REDIS_REPLY_STRING || !e->str) continue;
			d = redisCommand(c, "DEL %s", e->str);
			if (!d) {
				freeReplyObject(rep);
				release(slot, 1);
				set_up(0);
				return -1;
			}
			deleted += (int)d->integer;
			freeReplyObject(d);
		}
		freeReplyObject(rep);
	} while (cursor != 0);
	release(slot, 0);
	set_up(1);
	return deleted;
}

int mm_redis_scan(const char *pattern, char keys[][256], int max)
{
    redisContext *c = NULL;
    int slot = acquire(&c);
    long long cursor = 0;
    int n = 0;

    if (slot < 0) return -1;
    do {
        redisReply *rep = redisCommand(c, "SCAN %lld MATCH %s COUNT 500", cursor, pattern);
        size_t i;
        if (!rep || rep->type != REDIS_REPLY_ARRAY || rep->elements != 2) {
            if (rep) freeReplyObject(rep);
            release(slot, 1);
            set_up(0);
            return -1;
        }
        /* Guard each reply element before dereferencing ->str (mirrors mm_redis_get's type
         * check): a correct Redis returns string elements, but a malformed reply must not
         * NULL-deref on this warrant-enumeration path. Bad cursor -> end scan; bad key -> skip. */
        cursor = (rep->element[0]->type == REDIS_REPLY_STRING && rep->element[0]->str)
                 ? strtoll(rep->element[0]->str, NULL, 10) : 0;
        for (i = 0; i < rep->element[1]->elements && n < max; i++) {
            redisReply *e = rep->element[1]->element[i];
            if (e->type != REDIS_REPLY_STRING || !e->str) continue;
            switch_copy_string(keys[n], e->str, 256);
            n++;
        }
        freeReplyObject(rep);
    } while (cursor != 0 && n < max);
    release(slot, 0);
    set_up(1);
    return n;
}

switch_status_t mm_redis_incrby(const char *key, long delta, int ttl_s, long *out)
{
	redisContext *c = NULL;
	redisReply *rep;
	int slot = acquire(&c);

	if (slot < 0) return SWITCH_STATUS_FALSE;
	rep = redisCommand(c, "INCRBY %s %ld", key, delta);
	if (!rep) { release(slot, 1); set_up(0); return SWITCH_STATUS_FALSE; }
	if (rep->type != REDIS_REPLY_INTEGER) { freeReplyObject(rep); release(slot, 0); set_up(1); return SWITCH_STATUS_FALSE; }
	*out = (long)rep->integer;
	freeReplyObject(rep);
	if (ttl_s > 0) {
		rep = redisCommand(c, "EXPIRE %s %d", key, ttl_s);
		if (!rep) { release(slot, 1); set_up(0); return SWITCH_STATUS_FALSE; }
		freeReplyObject(rep);
	}
	release(slot, 0);
	set_up(1);
	return SWITCH_STATUS_SUCCESS;
}

int mm_redis_up(void)
{
	/* status probe: cheap PING so "down" recovers/degrades live */
	redisContext *c = NULL;
	int slot = acquire(&c);
	if (slot < 0) return 0;
	{
		redisReply *rep = redisCommand(c, "PING");
		int ok = rep != NULL;
		if (rep) freeReplyObject(rep);
		release(slot, !ok);
		set_up(ok);
		return ok;
	}
}

const char *mm_redis_prefix(void)   { return R.prefix; }
const char *mm_redis_endpoint(void) { return R.endpoint; }
