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

#ifndef MM_CONFIG_H
#define MM_CONFIG_H
#include <switch.h>
#include "mm_redis.h"
#include "mm_hook_plan.h"
#include <openssl/evp.h>
#include <openssl/x509.h>

#define MM_STIR_CERT_MAX 8

typedef struct mm_stir_cfg {
	int  configured;                 /* <stir> present */
	char mode[16];                   /* "local" (default) | "external" (seam stub) */
	int  cert_cache_ttl;             /* Redis SETEX for resolved certs (default 3600) */
	/* STI-AS */
	int  as_enabled;
	char as_attest[4];               /* "A" | "B" | "C" */
	char as_x5u[256];                /* cert URL placed in the Identity header */
	EVP_PKEY *as_key;                /* loaded EC P-256 private key, or NULL */
	/* STI-VS */
	int  vs_enabled;
	int  vs_iat_freshness;           /* max PASSporT age, seconds (default 60) */
	X509_STORE *vs_store;            /* trusted STI-CA roots, or NULL */
	struct { char x5u[256]; X509 *cert; } vs_certs[MM_STIR_CERT_MAX]; /* operator-pinned by URL */
	int  vs_cert_count;
	/* spam analytics */
	int  spam_configured;
	int  spam_threshold;             /* 0..100 */
	char spam_action[16];            /* "voicemail" | "announce" */
	char spam_target[256];           /* voicemail URI (action=voicemail) */
	char spam_announce_id[32];       /* SP4 <announce id> (action=announce) */
} mm_stir_cfg_t;

void mm_stir_cfg_free(mm_stir_cfg_t *s);

struct mm_analysis;

typedef struct mm_settings {
	char scscf_gateway[64];
	char cs_gateway[64];      /* ICS T-ADS: CS-domain breakout gateway; "" = T-ADS disabled */
	int profile_cache_ttl;
	int max_diversions;
	int no_reply_timer;
	int ccbs_recall_window;   /* CCBS/CCNR: seconds a pending recall record stays valid */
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
	char reverse_stn[128];         /* reverse SRVCC (CS->PS) trigger R-URI; "" = disabled */
	char e_stn_sr[128];            /* emergency SRVCC (EATF) trigger R-URI; "" = disabled */
	int  eatf;                     /* deploy as EATF: gate e_stn_sr; 0 = not an EATF node */
	char node_id[64];              /* identity for the Redis anchor owner-pointer */
	char anchor_media_mode[16];    /* "full" (this sub-project, S0b) | "proxy" (rejected: hibernates) */
	char media_mode[16];           /* MRFP/media (shared with CONF): "local" | "mrfp" */
	char mrfp_gateway[64];         /* sofia gateway for mode=mrfp; unused in local */
	char prbt_media_dir[256];      /* PRBT: base dir for <media-code>.wav */
	char hook_media_dir[256];      /* root for hook PLAY_MEDIA files; default = prbt_media_dir */
	char ringback_tone[128];       /* network RBT/LBT: tone_stream spec or file */
	struct { char id[32]; char file[256]; } announce[8];
	int announce_count;
	int reg_default_expires;   /* fallback when a REGISTER omits expiry */
	int dialog_count_ttl;      /* self-heal ceiling for a missed decrement */
} mm_settings_t;

#define MM_WILDCARD_MAX 32
#define MM_RESOLVE_MAP_MAX 64

typedef struct { char match[128]; char impu[256]; } mm_wildcard_t;   /* PCRE -> canonical profile IMPU */
typedef struct { char e164[64]; char rn[64]; }      mm_lnp_map_t;
typedef struct { char e164[64]; char uri[256]; }    mm_enum_map_t;

typedef struct mm_identity {
	mm_wildcard_t wildcards[MM_WILDCARD_MAX]; int wildcard_count;
	char resolve_mode[16];        /* "local" (default) | "external" (seam stub) */
	char external_gateway[64];    /* parsed, unused by the local renderer */
	int  lnp_enabled;  char lnp_trig_cat[128]; char lnp_trig_prefix[32];
	mm_lnp_map_t  lnp_map[MM_RESOLVE_MAP_MAX];  int lnp_count;
	int  orig_lnp_enabled; char orig_lnp_trig_cat[128]; char orig_lnp_trig_prefix[32];
	int  orig_lnp_splice_ruri;
	int  enum_enabled; char enum_trig_cat[128]; char enum_trig_prefix[32];
	mm_enum_map_t enum_map[MM_RESOLVE_MAP_MAX]; int enum_count;
} mm_identity_t;

#define MM_EMERG_NUM_MAX 16
#define MM_MPS_NS_MAX 8

typedef struct mm_emerg_cfg {
	int  configured;                        /* <emergency> present */
	char urn_prefix[64];                    /* service-urn-prefix (default "urn:service:sos") */
	char marker_var[64];                    /* upstream-marker-var channel var, "" = disabled */
	int  charge;                            /* 0 = skip Ro for emergency (default), 1 = keep */
	char numbers[MM_EMERG_NUM_MAX][24];     /* dialled emergency numbers (digits) */
	int  number_count;
	int  mps_configured;                    /* <priority> present */
	int  mps_bypass_barring;                /* 1 = MPS bypasses barring (default) */
	char mps_ns[MM_MPS_NS_MAX][16];         /* Resource-Priority namespace whitelist */
	int  mps_ns_count;
	int  mps_bypass_charging_deny;          /* 1 = MPS exempt from OCS-unreachable charging deny (default 0) */
} mm_emerg_cfg_t;

#define MM_ROAM_MAX 32
typedef struct { char match[64]; char policy[8]; char route[256]; int anchor; } mm_roam_entry_t;
typedef struct mm_roam_cfg {
	int  configured;              /* <roaming> present */
	char mode[16];                /* "local" (default) | "external" (seam stub) */
	char home_network_id[128];    /* reported only in SP9 */
	char default_policy[8];       /* "home" (default) | "lbo" | "trf" */
	mm_roam_entry_t entries[MM_ROAM_MAX];
	int  entry_count;
} mm_roam_cfg_t;

#define MM_LI_EP_MAX 8
typedef struct { char name[64]; char x2[256]; char x3[256]; } mm_li_endpoint_t;
typedef struct mm_li_cfg {
	int  configured;                   /* <lawful-intercept> present */
	char mode[16];                     /* "local" (sink proof) | "external" (real LIG, stub) */
	char iri_sink[256];                /* local-mode X2 sink dir */
	char cc_sink[256];                 /* local-mode X3 media sink dir */
	mm_li_endpoint_t endpoints[MM_LI_EP_MAX];  /* named delivery endpoints (topology, config-only) */
	int  endpoint_count;
} mm_li_cfg_t;

typedef struct mm_imssf_cfg {
	int  configured;              /* <im-ssf> present */
	int  enabled;                 /* enabled="true" */
	int  arm[4];                  /* [0]=setup [1]=answer [2]=disconnect [3]=ss */
	int  require_subscription;    /* gate emit on profile camel-subscription-info */
} mm_imssf_cfg_t;

typedef struct mm_ics_cfg {
	int  configured;              /* <ics> present */
	char msc_server_trunk[64];    /* trusted I2 ingress sofia profile name; "" = I2 recognition off */
} mm_ics_cfg_t;

typedef struct {
	int  enabled;
	char driver[16];                /* "http" | "none"; "grpc" reserved */
	char url[256];
	char vendor[32];                /* config-supplied; never sniffed from the XML */
	int  timeout_ms;
	int  connect_timeout_ms;
	int  fail_open;                 /* 1 = FAIL_OPEN (default), 0 = FAIL_CLOSED */
	int  fail_code;
	/* 160, not a rounder 256/512: header_allowlist is packed last into the
	 * 9-field colon-joined tuple that cfg_hook stuffs into row->col[3], a
	 * single 256-byte (255-usable) shared list-row column (MM_CFG_LIST_COLS
	 * in mm_cfg_db.h). The numeric fields ahead of it eat ~85 bytes, leaving
	 * ~170 real bytes -- 160 fits with margin. See load_hook() in
	 * mm_config.c for the load-time guard that rejects an oversized tuple
	 * instead of silently truncating it here. */
	char header_allowlist[160];     /* comma-separated */
	int  breaker_threshold;
	int  breaker_cooldown_secs;
	int  max_response_bytes;
} mm_hook_point_cfg_t;

typedef struct mm_hook_cfg {
	int configured;                 /* <hook> section enabled */
	int pool_size;
	int worker_threads;
	int queue_depth;
	/* MODIFY_SDP tap sink directory. Empty (the default) leaves the tap inert:
	 * the action still validates and still forces the anchor, but no recording
	 * starts -- same "marker-only, gap logged" convention mm_li_cc_attach()
	 * uses for an unconfigured cc-sink. */
	char media_sink_dir[256];
	mm_hook_point_cfg_t entries[MM_HOOK_POINT_MAX];
} mm_hook_cfg_t;

typedef struct mm_cfg_gen {
	switch_memory_pool_t *pool;
	int refs;
	mm_settings_t st;
	struct mm_analysis *analysis;   /* number-analysis engine; NULL when na_dsn is empty or the index failed to load */
	mm_identity_t identity;         /* SP6: wildcard IMPU + ENUM/LNP resolve tables */
	mm_emerg_cfg_t emerg;           /* SP7: emergency-session + MPS handling */
	mm_stir_cfg_t stir;             /* SP8: STIR/SHAKEN */
	mm_roam_cfg_t roam;             /* SP9: roaming (LBO/RAVEL/TRF) */
	mm_li_cfg_t li;                 /* SP10: lawful interception (X1/X2/X3) */
	mm_imssf_cfg_t imssf;           /* SP11: IM-SSF DP event hook */
	mm_ics_cfg_t ics;                /* ICS: I2 ingress trust config */
	mm_hook_cfg_t hook;               /* external policy hook: per-point config */
	char source[16];                /* "db" | "redis" */
	char na_dsn[256];               /* DB connection string for number-analysis; Task 10 populates */
	int  na_poll_secs;              /* na_config.revision poll cadence; 0 disables polling */
	int  na_debounce_ms;            /* collapse a burst of invalidations into one rebuild */
	char na_channel[64];            /* redis pub/sub channel carrying invalidation hints */
	char    cfg_dsn[256];       /* DB connection string for module configuration */
	int     cfg_poll_secs;      /* cfg_config.revision poll cadence; 0 disables polling */
	int     cfg_debounce_ms;    /* collapse a burst of invalidations into one reload */
	char    cfg_channel[64];    /* redis pub/sub channel carrying invalidation hints */
	int64_t cfg_revision;       /* cfg_config.revision this generation was built from */
} mm_cfg_gen_t;

switch_status_t mm_config_init(switch_memory_pool_t *pool);
mm_cfg_gen_t *mm_config_acquire(void);     /* takes a reference; release when done */
void mm_config_release(mm_cfg_gen_t *gen);
switch_status_t mm_config_load_and_swap(int startup, char *errbuf, size_t errlen);
void mm_config_shutdown(void);
void mm_config_parse_ha(switch_xml_t cfg, mm_redis_ha_cfg_t *ha);

#endif
