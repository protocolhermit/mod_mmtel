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

#include "mm_redis.h"
#include "mm_crc16.h"
#include <hiredis/hiredis.h>
#include <poll.h>

#define MM_REDIS_MAX_POOL 32
#define MM_CNODE_MAX      64
#define MM_REDIS_SLOTS    16384
#define MM_EXEC_MAX_REDIRECT 5

typedef struct {
	char host[64];
	int port;
	redisContext *conns[MM_REDIS_MAX_POOL];
	int in_use[MM_REDIS_MAX_POOL];
	int is_master;                 /* learned from CLUSTER SLOTS */
	int cluster_side;              /* 0 = primary, 1 = dr (Task 5) */
} mm_cnode_t;

static struct {
	/* --- SP1 single-endpoint state (used when ha.cluster == 0) --- */
	char host[64];
	int port;
	char endpoint[80];
	redisContext *conns[MM_REDIS_MAX_POOL];
	int in_use[MM_REDIS_MAX_POOL];
	int up;            /* last-op health, drives the status line + warn-on-transition */

	/* --- shared --- */
	int timeout_ms;
	int pool_size;
	char prefix[32];
	switch_mutex_t *mutex;
	switch_memory_pool_t *pool;
	mm_redis_ha_cfg_t ha;   /* cluster/DR config; ha.cluster==0 => SP1 single-endpoint */

	/* --- cluster state (used when ha.cluster == 1) --- */
	mm_cnode_t nodes[MM_CNODE_MAX];
	int node_count;
	int16_t slot_owner[MM_REDIS_SLOTS];   /* node index per slot, -1 = unknown */
	int slot_map_valid;
	int active_dr;         /* 1 = currently serving DR cluster (Task 5) */
	int failover_count;    /* cumulative primary->DR switches (Task 5) */
	int active_side;       /* 0 = primary, 1 = dr (the side slot_owner currently maps) */
	int primary_fail_run;  /* consecutive primary-side hard failures */
	time_t last_probe;     /* last primary re-probe (fail-back cadence) */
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

/* ==== cluster client (used when R.ha.cluster == 1) ==== */

static redisContext *cnode_connect(mm_cnode_t *nd)
{
	struct timeval tv = { R.timeout_ms / 1000, (R.timeout_ms % 1000) * 1000 };
	redisContext *c = redisConnectWithTimeout(nd->host, nd->port, tv);
	if (!c || c->err) { if (c) redisFree(c); return NULL; }
	redisSetTimeout(c, tv);
	return c;
}

/* Find or create a node table entry for host:port. Caller holds R.mutex. */
static int cnode_find_or_add(const char *host, int port, int side)
{
	int i;
	for (i = 0; i < R.node_count; i++)
		if (R.nodes[i].port == port && !strcmp(R.nodes[i].host, host)) return i;
	if (R.node_count >= MM_CNODE_MAX) return -1;
	i = R.node_count++;
	memset(&R.nodes[i], 0, sizeof(R.nodes[i]));
	switch_snprintf(R.nodes[i].host, sizeof(R.nodes[i].host), "%s", host);
	R.nodes[i].port = port;
	R.nodes[i].cluster_side = side;
	return i;
}

/* Acquire a live connection from node idx's pool; returns slot or -1. */
static int cnode_acquire(int idx, redisContext **out)
{
	mm_cnode_t *nd = &R.nodes[idx];
	int i;
	switch_mutex_lock(R.mutex);
	for (i = 0; i < R.pool_size; i++) {
		if (nd->in_use[i]) continue;
		nd->in_use[i] = 1;
		switch_mutex_unlock(R.mutex);
		if (!nd->conns[i]) nd->conns[i] = cnode_connect(nd);
		if (nd->conns[i]) { *out = nd->conns[i]; return i; }
		switch_mutex_lock(R.mutex);
		nd->in_use[i] = 0;
	}
	switch_mutex_unlock(R.mutex);
	return -1;
}

static void cnode_release(int idx, int slot, int broken)
{
	mm_cnode_t *nd = &R.nodes[idx];
	switch_mutex_lock(R.mutex);
	if (broken && nd->conns[slot]) { redisFree(nd->conns[slot]); nd->conns[slot] = NULL; }
	nd->in_use[slot] = 0;
	switch_mutex_unlock(R.mutex);
}

/* Issue CLUSTER SLOTS against any reachable node and (re)build slot_owner[].
 * Caller must NOT hold R.mutex. Returns 0 on success, -1 if no node answered. */
static int slot_map_build(void)
{
	int seed, got = 0;
	/* Try each known node until one answers CLUSTER SLOTS. */
	for (seed = 0; seed < R.node_count && !got; seed++) {
		redisContext *c = NULL;
		int ps;
		redisReply *rep;
		size_t i;
		if (R.nodes[seed].cluster_side != R.active_side) continue;
		ps = cnode_acquire(seed, &c);
		if (ps < 0) continue;
		rep = redisCommand(c, "CLUSTER SLOTS");
		if (!rep || rep->type != REDIS_REPLY_ARRAY) {
			if (rep) freeReplyObject(rep);
			cnode_release(seed, ps, 1);
			continue;
		}
		switch_mutex_lock(R.mutex);
		memset(R.slot_owner, -1, sizeof(R.slot_owner));
		for (i = 0; i < rep->elements; i++) {
			redisReply *range = rep->element[i];   /* [start, end, [ip,port,id], ...replicas] */
			int start, end, s, idx;
			const char *mip; int mport;
			if (range->type != REDIS_REPLY_ARRAY || range->elements < 3) continue;
			start = (int)range->element[0]->integer;
			end   = (int)range->element[1]->integer;
			if (range->element[2]->type != REDIS_REPLY_ARRAY ||
			    range->element[2]->elements < 2) continue;
			mip   = range->element[2]->element[0]->str;
			mport = (int)range->element[2]->element[1]->integer;
			if (!mip) continue;
			idx = cnode_find_or_add(mip, mport, R.active_side);
			if (idx < 0) continue;
			R.nodes[idx].is_master = 1;
			for (s = start; s <= end && s < MM_REDIS_SLOTS; s++) R.slot_owner[s] = (int16_t)idx;
		}
		R.slot_map_valid = 1;
		switch_mutex_unlock(R.mutex);
		freeReplyObject(rep);
		cnode_release(seed, ps, 0);
		got = 1;
	}
	return got ? 0 : -1;
}

/* Seed the node table for `side` from config and (re)build its slot map.
 * Caller must NOT hold R.mutex. Returns 0 if the side is reachable.
 * ponytail: one slot_owner rebuilt per active side; a two-map cache is only
 * worth it if failover flaps hot. */
static int activate_side(int side)
{
	mm_redis_node_t *seeds = side ? R.ha.dr : R.ha.primary;
	int count = side ? R.ha.dr_count : R.ha.primary_count, i;
	switch_mutex_lock(R.mutex);
	R.active_side = side;
	R.slot_map_valid = 0;
	memset(R.slot_owner, -1, sizeof(R.slot_owner));
	/* Clear the previously-active side's stale masters so SCAN/reachability don't
	 * count both DCs after a fail-back. slot_map_build re-sets is_master for `side`. */
	for (i = 0; i < R.node_count; i++)
		if (R.nodes[i].cluster_side != side) R.nodes[i].is_master = 0;
	for (i = 0; i < count; i++) cnode_find_or_add(seeds[i].host, seeds[i].port, side);
	switch_mutex_unlock(R.mutex);
	return slot_map_build();
}

/* Called on a cluster op's terminal outcome. ok=1 success, ok=0 hard failure.
 * On the primary side, N consecutive failures switch to DR (if configured).
 * Caller must NOT hold R.mutex (activate_side does blocking I/O). */
static void ha_note(int ok)
{
	if (ok) { R.primary_fail_run = 0; return; }
	if (R.active_side != 0) return;              /* already on DR: nothing above it */
	if (++R.primary_fail_run < R.ha.failover_threshold) return;
	if (R.ha.dr_count == 0) return;              /* HA-only: no DR to switch to */
	R.failover_count++;
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		"MM_HA failover redis-dc=dr (primary failed %d times)\n", R.primary_fail_run);
	R.active_dr = 1;
	activate_side(1);
	R.primary_fail_run = 0;
}

/* Parse "MOVED 3999 127.0.0.1:6381" / "ASK 3999 127.0.0.1:6381" -> host,port.
 * Returns 1 on parse success. */
static int parse_redirect(const char *err, char *host, size_t hlen, int *port)
{
	const char *sp = strrchr(err, ' ');   /* last field is host:port */
	const char *colon;
	if (!sp) return 0;
	sp++;
	colon = strrchr(sp, ':');
	if (!colon) return 0;
	switch_snprintf(host, hlen, "%.*s", (int)(colon - sp), sp);
	*port = atoi(colon + 1);
	return *port > 0;
}

/* Execute one single-key command in cluster mode, following MOVED/ASK.
 * Caller frees the returned reply; NULL => hard failure (health already updated).
 *
 * ponytail: ASK is followed with a LOCAL forced-node index (forced_idx) that pins the
 * one immediate retry to the ASK target without touching the shared slot_owner[] map —
 * mutating the shared map for an ASK would misroute other threads' ops that legitimately
 * hash to the pinned slot. MOVED (a real ownership change) does refresh the map globally.
 * Swap in hiredis-cluster if multi-key/ASK churn ever grows. */
static redisReply *mm_exec_cluster(const char *key, const char *fmt, va_list ap)
{
	int slot = mm_key_hash_slot(key);
	int idx, redirects = 0, asking = 0, forced_idx = -1;
	if (!R.slot_map_valid && slot_map_build() < 0) { set_up(0); return NULL; }

	for (;;) {
		redisContext *c = NULL;
		int ps;
		redisReply *rep;
		va_list ap2;

		if (forced_idx >= 0) {
			idx = forced_idx;
			forced_idx = -1;             /* one-shot: this retry only */
		} else {
			switch_mutex_lock(R.mutex);
			idx = (slot >= 0) ? R.slot_owner[slot] : -1;
			switch_mutex_unlock(R.mutex);
			if (idx < 0) {                       /* unknown slot: rebuild once */
				if (redirects++ >= MM_EXEC_MAX_REDIRECT || slot_map_build() < 0) { set_up(0); return NULL; }
				switch_mutex_lock(R.mutex); idx = R.slot_owner[slot]; switch_mutex_unlock(R.mutex);
				if (idx < 0) { set_up(0); return NULL; }
			}
		}

		ps = cnode_acquire(idx, &c);
		if (ps < 0) {                        /* node unreachable: rebuild map, retry bounded */
			int was_dr = R.active_dr;
			asking = 0;                      /* ASK target unreachable: don't carry ASKING over */
			ha_note(0);
			if (!was_dr && R.active_dr) continue;   /* switched to DR: retry there */
			if (redirects++ >= MM_EXEC_MAX_REDIRECT) { set_up(0); return NULL; }
			slot_map_build();
			continue;
		}
		if (asking) { redisReply *a = redisCommand(c, "ASKING"); if (a) freeReplyObject(a); asking = 0; }

		va_copy(ap2, ap);
		rep = redisvCommand(c, fmt, ap2);
		va_end(ap2);

		if (!rep) { cnode_release(idx, ps, 1); ha_note(0); set_up(0); return NULL; }

		if (rep->type == REDIS_REPLY_ERROR && rep->str &&
		    (!strncmp(rep->str, "MOVED ", 6) || !strncmp(rep->str, "ASK ", 4))) {
			int is_ask = (rep->str[0] == 'A');
			char rhost[64]; int rport;
			int ok = parse_redirect(rep->str, rhost, sizeof(rhost), &rport);
			freeReplyObject(rep);
			cnode_release(idx, ps, 0);
			if (!ok || redirects++ >= MM_EXEC_MAX_REDIRECT) { set_up(0); return NULL; }
			if (is_ask) {
				int t;
				switch_mutex_lock(R.mutex);
				t = cnode_find_or_add(rhost, rport, R.active_side);
				switch_mutex_unlock(R.mutex);
				if (t < 0) { set_up(0); return NULL; }
				forced_idx = t;              /* pin next iteration to the ASK target */
				asking = 1;
			} else {
				slot_map_build();            /* MOVED: refresh and retry */
				slot = mm_key_hash_slot(key);
			}
			continue;
		}

		cnode_release(idx, ps, 0);
		ha_note(1);
		set_up(1);
		return rep;
	}
}

/* Public single-key executor: dispatches to cluster or SP1 single-endpoint. */
static redisReply *mm_exec(const char *key, const char *fmt, ...)
{
	va_list ap;
	redisReply *rep;
	va_start(ap, fmt);
	if (R.ha.cluster) {
		rep = mm_exec_cluster(key, fmt, ap);
	} else {
		redisContext *c = NULL;
		int slot = acquire(&c);
		if (slot < 0) { va_end(ap); return NULL; }
		rep = redisvCommand(c, fmt, ap);
		if (!rep) { release(slot, 1); set_up(0); va_end(ap); return NULL; }
		release(slot, 0);
		set_up(1);
	}
	va_end(ap);
	return rep;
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
	R.pool = pool;
	R.up = -1;                     /* first set_up() always logs */
	if (!R.ha.cluster) {           /* SP1 single-endpoint bootstrap; cluster health comes from slot_map_build below */
		redisContext *c = NULL;
		int slot = acquire(&c);
		if (slot >= 0) {
			redisReply *rep = redisCommand(c, "PING");
			set_up(rep != NULL);
			if (rep) freeReplyObject(rep);
			release(slot, rep == NULL);
		}
	}
	if (R.ha.cluster) {
		int i;
		switch_mutex_lock(R.mutex);
		memset(R.slot_owner, -1, sizeof(R.slot_owner));
		for (i = 0; i < R.ha.primary_count; i++)
			cnode_find_or_add(R.ha.primary[i].host, R.ha.primary[i].port, 0);
		switch_mutex_unlock(R.mutex);
		if (slot_map_build() == 0) set_up(1);   /* one node answered => cluster reachable */
	}
	return SWITCH_STATUS_SUCCESS;  /* redis down is non-fatal by design */
}

void mm_redis_shutdown(void)
{
	int i, j;
	for (i = 0; i < MM_REDIS_MAX_POOL; i++) {
		if (R.conns[i]) { redisFree(R.conns[i]); R.conns[i] = NULL; }
	}
	for (i = 0; i < R.node_count; i++)
		for (j = 0; j < MM_REDIS_MAX_POOL; j++)
			if (R.nodes[i].conns[j]) { redisFree(R.nodes[i].conns[j]); R.nodes[i].conns[j] = NULL; }
}

switch_status_t mm_redis_get(const char *key, char **out_val)
{
	redisReply *rep = mm_exec(key, "GET %s", key);
	switch_status_t st;

	*out_val = NULL;
	if (!rep) return SWITCH_STATUS_FALSE;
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
	return st;
}

switch_status_t mm_redis_setex(const char *key, int ttl_s, const char *val)
{
	redisReply *rep = (ttl_s > 0)
		? mm_exec(key, "SETEX %s %d %b", key, ttl_s, val, strlen(val))
		: mm_exec(key, "SET %s %b", key, val, strlen(val));
	if (!rep) return SWITCH_STATUS_FALSE;
	freeReplyObject(rep);
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_redis_del(const char *key)
{
	redisReply *rep = mm_exec(key, "DEL %s", key);
	if (!rep) return SWITCH_STATUS_FALSE;
	freeReplyObject(rep);
	return SWITCH_STATUS_SUCCESS;
}

/* SCAN+DEL on one connection: each matched key is DELeted on the node it was scanned
 * from (in cluster mode that node owns the slot, so the DEL is correctly routed).
 * Returns count deleted, or -1 on a broken/malformed reply (caller marks conn broken). */
static int scan_del_one_node(redisContext *c, const char *pattern)
{
	long long cursor = 0;
	int deleted = 0;
	do {
		redisReply *rep = redisCommand(c, "SCAN %lld MATCH %s COUNT 500", cursor, pattern);
		size_t i;
		if (!rep || rep->type != REDIS_REPLY_ARRAY || rep->elements != 2) {
			if (rep) freeReplyObject(rep);
			return -1;
		}
		cursor = (rep->element[0]->type == REDIS_REPLY_STRING && rep->element[0]->str)
		         ? strtoll(rep->element[0]->str, NULL, 10) : 0;
		for (i = 0; i < rep->element[1]->elements; i++) {
			redisReply *e = rep->element[1]->element[i];
			redisReply *d;
			if (e->type != REDIS_REPLY_STRING || !e->str) continue;
			d = redisCommand(c, "DEL %s", e->str);
			if (!d) { freeReplyObject(rep); return -1; }
			deleted += (int)d->integer;
			freeReplyObject(d);
		}
		freeReplyObject(rep);
	} while (cursor != 0);
	return deleted;
}

int mm_redis_scan_del(const char *pattern)
{
	if (R.ha.cluster) {
		/* SCAN is not slot-routed: iterate every master; delete each key on its owner. */
		int idx, deleted = 0, any = 0;
		if (!R.slot_map_valid && slot_map_build() < 0) return -1;
		for (idx = 0; idx < R.node_count; idx++) {
			redisContext *c = NULL; int ps, r;
			if (R.nodes[idx].cluster_side != R.active_side) continue;   /* active DC only: don't union both sides after fail-back */
			if (!R.nodes[idx].is_master) continue;
			ps = cnode_acquire(idx, &c);
			if (ps < 0) continue;
			r = scan_del_one_node(c, pattern);
			cnode_release(idx, ps, r < 0);
			if (r < 0) continue;
			deleted += r; any = 1;
		}
		if (any) set_up(1);
		return any ? deleted : -1;
	}
	{   /* SP1 single-endpoint path (unchanged behaviour) */
		redisContext *c = NULL;
		int slot = acquire(&c), r;
		if (slot < 0) return -1;
		r = scan_del_one_node(c, pattern);
		release(slot, r < 0);
		set_up(r >= 0);
		return r;
	}
}

/* Run the SCAN cursor loop on one connection, appending keys starting at index n.
 * Returns the new count, or -1 on a malformed/broken reply (caller marks conn broken). */
static int scan_one_node_collect(redisContext *c, const char *pattern, char keys[][256], int max, int n)
{
    long long cursor = 0;
    do {
        redisReply *rep = redisCommand(c, "SCAN %lld MATCH %s COUNT 500", cursor, pattern);
        size_t i;
        if (!rep || rep->type != REDIS_REPLY_ARRAY || rep->elements != 2) {
            if (rep) freeReplyObject(rep);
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
    return n;
}

int mm_redis_scan(const char *pattern, char keys[][256], int max)
{
    int n = 0;
    if (R.ha.cluster) {
        /* SCAN is not slot-routed: iterate every master node and union results. */
        int idx, any = 0;
        if (!R.slot_map_valid && slot_map_build() < 0) return -1;
        for (idx = 0; idx < R.node_count && n < max; idx++) {
            redisContext *c = NULL; int ps, r;
            if (R.nodes[idx].cluster_side != R.active_side) continue;   /* active DC only: don't union both sides after fail-back */
            if (!R.nodes[idx].is_master) continue;
            ps = cnode_acquire(idx, &c);
            if (ps < 0) continue;
            r = scan_one_node_collect(c, pattern, keys, max, n);
            cnode_release(idx, ps, r < 0);
            if (r < 0) continue;
            n = r; any = 1;
        }
        if (any) set_up(1);
        return any ? n : -1;
    }
    {   /* SP1 single-endpoint path (unchanged behaviour) */
        redisContext *c = NULL;
        int slot = acquire(&c), r;
        if (slot < 0) return -1;
        r = scan_one_node_collect(c, pattern, keys, max, 0);
        release(slot, r < 0);
        set_up(r >= 0);
        return r;
    }
}

switch_status_t mm_redis_incrby(const char *key, long delta, int ttl_s, long *out)
{
	redisReply *rep = mm_exec(key, "INCRBY %s %ld", key, delta);
	if (!rep) return SWITCH_STATUS_FALSE;
	if (rep->type != REDIS_REPLY_INTEGER) { freeReplyObject(rep); return SWITCH_STATUS_FALSE; }
	*out = (long)rep->integer;
	freeReplyObject(rep);
	if (ttl_s > 0) {
		rep = mm_exec(key, "EXPIRE %s %d", key, ttl_s);
		if (!rep) return SWITCH_STATUS_FALSE;
		freeReplyObject(rep);
	}
	return SWITCH_STATUS_SUCCESS;
}

int mm_redis_up(void)
{
	/* status probe: cheap PING so "down" recovers/degrades live */
	if (R.ha.cluster) {
		/* Probe an active-side master, not R.host:R.port (a cluster deploy never
		 * configures the single endpoint). Try masters until one answers. */
		int idx;
		if (!R.slot_map_valid && slot_map_build() < 0) { set_up(0); return 0; }
		for (idx = 0; idx < R.node_count; idx++) {
			redisContext *c = NULL; int ps; redisReply *rep; int ok;
			if (R.nodes[idx].cluster_side != R.active_side) continue;
			if (!R.nodes[idx].is_master) continue;
			ps = cnode_acquire(idx, &c);
			if (ps < 0) continue;
			rep = redisCommand(c, "PING");
			ok = rep != NULL;
			if (rep) freeReplyObject(rep);
			cnode_release(idx, ps, !ok);
			if (ok) { set_up(1); return 1; }
		}
		set_up(0);
		return 0;
	}
	{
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
}

const char *mm_redis_prefix(void)   { return R.prefix; }
const char *mm_redis_endpoint(void) { return R.endpoint; }

int mm_redis_ha_cluster(void) { return R.ha.cluster; }
int mm_redis_ha_active_dr(void) { return R.active_dr; }

int mm_redis_ha_nodes_reachable(void)
{
	int i, j, live = 0;
	switch_mutex_lock(R.mutex);
	for (i = 0; i < R.node_count; i++) {
		int has = 0;
		if (R.nodes[i].cluster_side != R.active_side) continue;   /* only the active cluster */
		for (j = 0; j < R.pool_size; j++) if (R.nodes[i].conns[j]) { has = 1; break; }
		/* count a node reachable if it has an open conn OR was just added (untried).
		 * Cross-side stale masters are now cleared in activate_side, so a fail-back no
		 * longer overcounts the other DC. ponytail: is_master can still be briefly stale on
		 * a same-side node that died since the last slot_map_build (overcount by 1 until the
		 * next rebuild); a live PING-per-node here isn't worth the status-line cost. */
		if (has || R.nodes[i].is_master) live++;
	}
	switch_mutex_unlock(R.mutex);
	return live;
}

int mm_redis_ha_slot_coverage(void)
{
	int s, c = 0;
	switch_mutex_lock(R.mutex);
	for (s = 0; s < MM_REDIS_SLOTS; s++) if (R.slot_owner[s] >= 0) c++;
	switch_mutex_unlock(R.mutex);
	return c;
}

int mm_redis_ha_failover_count(void) { return R.failover_count; }

void mm_redis_ha_probe(void)
{
	if (!R.ha.cluster || !R.active_dr) return;   /* only meaningful while on DR */
	R.last_probe = switch_epoch_time_now(NULL);
	/* Try to rebuild the primary side; if it answers, fail back. */
	{
		int saved_side = R.active_side, saved_dr = R.active_dr;
		if (activate_side(0) == 0) {
			R.active_dr = 0;
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
				"MM_HA failback redis-dc=primary\n");
		} else {
			/* primary still down: restore DR as active */
			R.active_side = saved_side; R.active_dr = saved_dr;
			activate_side(1);
		}
	}
}

/* ==== pub/sub subscriber ==== */

#define MM_SUB_POLL_MS      500    /* how often the loop checks the stop flag */
#define MM_SUB_RECONNECT_MS 1000

static struct {
	switch_thread_t  *thread;
	volatile int      running;
	int               up;
	char              channel[64];
	mm_redis_sub_cb_t cb;
	void             *user_data;
} SUB;

/* Any reachable node will do in cluster mode: a plain PUBLISH is broadcast on
 * the cluster bus, so there is no slot to route to. */
static int sub_endpoint(char *host, size_t hostlen, int *port)
{
	int found = 0;
	switch_mutex_lock(R.mutex);
	if (R.ha.cluster && R.node_count) {
		int i;
		for (i = 0; i < R.node_count; i++) {
			if (R.nodes[i].cluster_side != R.active_side) continue;
			switch_copy_string(host, R.nodes[i].host, hostlen);
			*port = R.nodes[i].port;
			found = 1;
			break;
		}
	} else {
		switch_copy_string(host, R.host, hostlen);
		*port = R.port;
		found = 1;
	}
	switch_mutex_unlock(R.mutex);
	return found;
}

static redisContext *sub_connect(void)
{
	struct timeval tv = { R.timeout_ms / 1000, (R.timeout_ms % 1000) * 1000 };
	char host[64] = "";
	int port = 0;
	redisContext *c;
	redisReply *rep;

	if (!sub_endpoint(host, sizeof(host), &port)) return NULL;

	c = redisConnectWithTimeout(host, port, tv);
	if (!c || c->err) {
		if (c) redisFree(c);
		return NULL;
	}
	/* Connect timeout only. The read side must block indefinitely -- a
	 * subscriber is idle by design, and a read timeout would poison the
	 * hiredis context on every quiet interval. poll() provides the wakeups. */
	rep = redisCommand(c, "SUBSCRIBE %s", SUB.channel);
	if (!rep) { redisFree(c); return NULL; }
	freeReplyObject(rep);

	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	                  "mmtel: subscribed to %s on %s:%d\n", SUB.channel, host, port);
	return c;
}

static void sub_dispatch(redisReply *r)
{
	/* A message is ["message", <channel>, <payload>]. The payload is read for
	 * the log line and nothing else: §6.2 -- the message is a hint, the
	 * database is the truth. That is what makes a dropped, duplicated or
	 * differently-shaped message harmless. */
	if (!r || r->type != REDIS_REPLY_ARRAY || r->elements != 3) return;
	if (!r->element[0] || !r->element[0]->str) return;
	if (strcmp(r->element[0]->str, "message")) return;
	if (SUB.cb) {
		SUB.cb(r->element[1] ? r->element[1]->str : "",
		       r->element[2] && r->element[2]->str ? r->element[2]->str : "",
		       SUB.user_data);
	}
}

static void *SWITCH_THREAD_FUNC sub_run(switch_thread_t *thread, void *obj)
{
	redisContext *c = NULL;
	(void)thread; (void)obj;

	while (SUB.running) {
		struct pollfd pfd;
		int rc;

		if (!c) {
			if (!(c = sub_connect())) {
				if (SUB.up) {
					SUB.up = 0;
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
					                  "mmtel: number-analysis subscriber down, "
					                  "falling back to the revision poll\n");
				}
				/* A subscriber that cannot connect may also mean the primary
				 * is gone; let the HA logic re-evaluate before the next try. */
				mm_redis_ha_probe();
				switch_yield(MM_SUB_RECONNECT_MS * 1000);
				continue;
			}
			SUB.up = 1;
			/* Reconnect means missed messages. Force a resync rather than
			 * assume nothing happened while we were away. */
			if (SUB.cb) SUB.cb(SUB.channel, "", SUB.user_data);
		}

		pfd.fd = c->fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		rc = poll(&pfd, 1, MM_SUB_POLL_MS);
		if (rc == 0) continue;                       /* idle; re-check running */
		if (rc < 0) {
			if (errno == EINTR) continue;
			redisFree(c); c = NULL; SUB.up = 0;
			continue;
		}

		if (redisBufferRead(c) != REDIS_OK) {        /* peer closed or errored */
			redisFree(c); c = NULL; SUB.up = 0;
			continue;
		}
		for (;;) {
			void *raw = NULL;
			if (redisGetReplyFromReader(c, &raw) != REDIS_OK) {
				redisFree(c); c = NULL; SUB.up = 0;
				break;
			}
			if (!raw) break;                          /* buffer drained */
			sub_dispatch((redisReply *)raw);
			freeReplyObject(raw);
		}
	}

	if (c) redisFree(c);
	SUB.up = 0;
	return NULL;
}

switch_status_t mm_redis_subscribe(const char *channel, mm_redis_sub_cb_t cb,
                                   void *user_data)
{
	switch_threadattr_t *attr = NULL;

	if (SUB.thread) return SWITCH_STATUS_FALSE;   /* one subscriber per module */
	memset(&SUB, 0, sizeof(SUB));
	switch_copy_string(SUB.channel, channel, sizeof(SUB.channel));
	SUB.cb = cb;
	SUB.user_data = user_data;
	SUB.running = 1;

	switch_threadattr_create(&attr, R.pool);
	switch_threadattr_detach_set(attr, 0);
	switch_threadattr_stacksize_set(attr, SWITCH_THREAD_STACKSIZE);
	if (switch_thread_create(&SUB.thread, attr, sub_run, NULL, R.pool)
	    != SWITCH_STATUS_SUCCESS) {
		SUB.running = 0;
		return SWITCH_STATUS_FALSE;
	}
	return SWITCH_STATUS_SUCCESS;
}

void mm_redis_unsubscribe(void)
{
	switch_status_t st;
	if (!SUB.thread) return;
	SUB.running = 0;
	/* The loop wakes at most MM_SUB_POLL_MS later; join rather than detach so
	 * the thread is provably out of this .so before it unmaps. */
	switch_thread_join(&st, SUB.thread);
	SUB.thread = NULL;
}

int mm_redis_sub_up(void) { return SUB.up; }
