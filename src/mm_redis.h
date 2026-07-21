#ifndef MM_REDIS_H
#define MM_REDIS_H
#include <switch.h>

switch_status_t mm_redis_init(switch_memory_pool_t *pool, const char *host, int port,
							  int timeout_ms, int pool_size, const char *key_prefix);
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

#endif
