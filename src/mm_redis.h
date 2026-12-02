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

#ifndef MM_REDIS_H
#define MM_REDIS_H
#include <switch.h>

#define MM_REDIS_SEED_MAX 16

typedef struct mm_redis_node { char host[64]; int port; } mm_redis_node_t;

typedef struct mm_redis_ha_cfg {
	int cluster;                 /* 1 = cluster client; 0 = SP1 single-endpoint */
	int failover_threshold;      /* consecutive primary failures before DR switch */
	int failback_probe_secs;     /* re-probe cadence for a downed primary */
	mm_redis_node_t primary[MM_REDIS_SEED_MAX]; int primary_count;
	mm_redis_node_t dr[MM_REDIS_SEED_MAX];      int dr_count;
} mm_redis_ha_cfg_t;

switch_status_t mm_redis_init(switch_memory_pool_t *pool, const char *host, int port,
							  int timeout_ms, int pool_size, const char *key_prefix,
							  const mm_redis_ha_cfg_t *ha);
void mm_redis_shutdown(void);
switch_status_t mm_redis_get(const char *key, char **out_val);
switch_status_t mm_redis_setex(const char *key, int ttl_s, const char *val);
switch_status_t mm_redis_del(const char *key);
int mm_redis_scan_del(const char *pattern);
/* Enumerate keys matching pattern into keys[] (bounded by max). Returns count, or -1 on error. */
int mm_redis_scan(const char *pattern, char keys[][256], int max);
/* Atomic INCRBY key delta, then set TTL. *out = new value. Non-fatal if redis down. */
switch_status_t mm_redis_incrby(const char *key, long delta, int ttl_s, long *out);
int mm_redis_up(void);
const char *mm_redis_prefix(void);
const char *mm_redis_endpoint(void);

int mm_redis_ha_cluster(void);
int mm_redis_ha_active_dr(void);
int mm_redis_ha_nodes_reachable(void);
int mm_redis_ha_slot_coverage(void);
int mm_redis_ha_failover_count(void);
/* Force a primary re-probe; on success while on DR, fail back to primary. */
void mm_redis_ha_probe(void);

/* Pub/sub subscriber.
 *
 * A subscribed connection cannot serve commands, so this gets its own context
 * and its own thread rather than borrowing one from the command pool.
 *
 * The callback runs on the subscriber thread and must not block: it exists to
 * wake something up, not to do work. It is also invoked once with an empty
 * payload after every (re)connect, because a reconnect means messages were
 * missed and the subscriber's job is to say "go and check". */
typedef void (*mm_redis_sub_cb_t)(const char *channel, const char *payload,
                                  void *user_data);

switch_status_t mm_redis_subscribe(const char *channel, mm_redis_sub_cb_t cb,
                                   void *user_data);
void mm_redis_unsubscribe(void);
int  mm_redis_sub_up(void);

#endif
