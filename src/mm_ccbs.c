#include "mm_ccbs.h"
#include "mm_redis.h"

static void ccbs_key(const char *callee_impu, const char *caller_impu, char *buf, size_t len)
{
	switch_snprintf(buf, len, "%s:ccbs:%s:%s", mm_redis_prefix(), callee_impu, caller_impu);
}

void mm_ccbs_register(const char *caller_impu, const char *callee_impu,
                      const char *target, int ttl_s)
{
	char key[512], blob[768];
	if (zstr(caller_impu) || zstr(callee_impu) || zstr(target) || !mm_redis_up()) return;
	ccbs_key(callee_impu, caller_impu, key, sizeof(key));
	switch_snprintf(blob, sizeof(blob), "%s\t%s\t%ld", caller_impu, target,
	                (long)switch_epoch_time_now(NULL));
	mm_redis_setex(key, ttl_s > 0 ? ttl_s : 3600, blob);
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	                  "MM_CCBS register caller=%s callee=%s target=%s ttl=%d\n",
	                  caller_impu, callee_impu, target, ttl_s);
}
