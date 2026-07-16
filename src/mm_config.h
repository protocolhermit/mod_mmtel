#ifndef MM_CONFIG_H
#define MM_CONFIG_H
#include <switch.h>

struct mm_analysis;

typedef struct mm_settings {
	char scscf_gateway[64];
	int profile_cache_ttl;
	int max_diversions;
	int no_reply_timer;
	char on_hss_failure[16];   /* "continue" | "reject" */
	char on_ocs_failure[16];   /* "terminate" | "continue" */
	char default_domain[64];
	char redis_host[64];
	int redis_port;
	int redis_timeout_ms;
	int redis_pool_size;
	char redis_prefix[32];
	char conf_factory_match[128];  /* PCRE matched against the Request-URI */
	char conf_room_prefix[64];
	char stn_sr[128];              /* SRVCC: Request-URI the MSC targets */
	char node_id[64];              /* identity for the Redis anchor owner-pointer */
	char anchor_media_mode[16];    /* "full" (this sub-project, S0b) | "proxy" (rejected: hibernates) */
	char media_mode[16];           /* MRFP/media (shared with CONF): "local" | "mrfp" */
	char mrfp_gateway[64];         /* sofia gateway for mode=mrfp; unused in local */
	char prbt_media_dir[256];      /* PRBT: base dir for <media-code>.wav */
	char ringback_tone[128];       /* network RBT/LBT: tone_stream spec or file */
	struct { char id[32]; char file[256]; } announce[8];
	int announce_count;
	int reg_default_expires;   /* fallback when a REGISTER omits expiry */
	int dialog_count_ttl;      /* self-heal ceiling for a missed decrement */
} mm_settings_t;

typedef struct mm_cfg_gen {
	switch_memory_pool_t *pool;
	int refs;
	mm_settings_t st;
	struct mm_analysis *analysis;   /* number-analysis engine; NULL only if config lacks <number-analysis> */
	char source[16];                /* "xml" | "redis" */
} mm_cfg_gen_t;

switch_status_t mm_config_init(switch_memory_pool_t *pool);
mm_cfg_gen_t *mm_config_acquire(void);     /* takes a reference; release when done */
void mm_config_release(mm_cfg_gen_t *gen);
switch_status_t mm_config_load_and_swap(int startup, char *errbuf, size_t errlen);
void mm_config_shutdown(void);

#endif
