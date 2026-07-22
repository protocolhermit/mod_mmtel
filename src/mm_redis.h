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

#endif
