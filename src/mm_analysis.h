#ifndef MM_ANALYSIS_H
#define MM_ANALYSIS_H
#include <switch.h>

#define MM_TOK 64
#define MM_NUM 64

typedef struct {
	char number[MM_NUM];      /* normalized output */
	char digits[MM_NUM];      /* pre-parsed input digits (the original dialled DN) */
	char lrn[MM_NUM];         /* routing number from ;rn=, "" if absent */
	int npdi;
	char location[MM_TOK];    /* resolved user-location, "" if none */
	char dn_set[MM_TOK];
	int member;
	char plan[MM_TOK];
	int rule_index;           /* matched rule index in plan, -1 = none */
	char category[MM_TOK];    /* "unknown" if no rule assigned one */
} mm_analysis_result_t;

typedef struct mm_analysis mm_analysis_t;

switch_status_t mm_analysis_build(switch_xml_t na_xml, switch_memory_pool_t *pool,
                                  mm_analysis_t **out, char *errbuf, size_t errlen);
switch_status_t mm_analysis_run(mm_analysis_t *an, const char *input, int is_called,
                                const char *call_source, const char *pani,
                                mm_analysis_result_t *res);
void mm_analysis_status(mm_analysis_t *an, switch_stream_handle_t *stream);
void mm_analysis_destroy(mm_analysis_t *an);

#endif
