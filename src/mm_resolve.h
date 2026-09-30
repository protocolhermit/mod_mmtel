/* mm_resolve.h */
#ifndef MM_RESOLVE_H
#define MM_RESOLVE_H
#include <switch.h>
#include "mm_config.h"
#include "mm_analysis.h"

#define MM_URI 256

typedef enum { MM_RESOLVE_NONE, MM_RESOLVE_LNP, MM_RESOLVE_ENUM, MM_RESOLVE_BOTH } mm_resolve_kind_t;

typedef struct {
	char rn[MM_NUM];            /* routing number (LNP), "" if none */
	int  npdi;                  /* portability established (dip or upstream) */
	char routed_uri[MM_URI];    /* ENUM-resolved routable SIP URI, "" if none */
	mm_resolve_kind_t hit_kind;
} mm_resolve_result_t;

switch_status_t mm_resolve_lnp(mm_cfg_gen_t *gen, const mm_analysis_result_t *callee,
                               int enabled, const char *trig_cat, const char *trig_prefix,
                               mm_resolve_result_t *out);
switch_status_t mm_resolve_run(mm_cfg_gen_t *gen, const mm_analysis_result_t *callee,
                               mm_resolve_result_t *out);
void mm_resolve_status(mm_cfg_gen_t *gen, switch_stream_handle_t *stream);
void mm_resolve_note_wildcard(void);   /* wildcard hit counter, called from mm_profile.c */

#endif
