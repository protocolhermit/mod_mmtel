#include "mm_analysis.h"
#include <ctype.h>

#define MM_MAX_PFXLEN 23
#define MM_MAX_RANGES 64
#define MM_MAX_RULES 64

typedef struct { uint64_t start; uint64_t end; } mm_range_t;

typedef struct mm_dnset {
	char name[MM_TOK];
	char plan[MM_TOK];
	switch_hash_t *exact;
	switch_hash_t *prefix_by_len[MM_MAX_PFXLEN + 1];
	mm_range_t ranges[MM_MAX_RANGES];
	int range_count;
	int total;
	struct mm_dnset *next;
} mm_dnset_t;

typedef struct {
	char access_type[MM_TOK];
	char param[MM_TOK];
	char match[128];
	char token[MM_TOK];
} mm_pani_rule_t;

typedef struct {
	int dir;                  /* 0 both, 1 calling, 2 called */
	char match[256];
	char replace[256];
	int has_replace;
	char category[MM_TOK];
} mm_plan_rule_t;

typedef struct mm_plan {
	char name[MM_TOK];
	mm_plan_rule_t rules[MM_MAX_RULES];
	int rule_count;
	struct mm_plan *next;
} mm_plan_t;

struct mm_analysis {
	switch_memory_pool_t *pool;
	switch_hash_t *dnsets;        /* name -> mm_dnset_t* */
	mm_dnset_t *dnset_list;
	switch_hash_t *pani_rules;    /* access-type -> mm_pani_rule_t* (Task 6) */
	switch_hash_t *combine;       /* "cs\x1ftoken" -> location (Task 6) */
	switch_hash_t *combine_wild;  /* cs -> location (Task 6) */
	switch_hash_t *locmap;        /* location -> dn-set name (Task 6) */
	char default_dnset[MM_TOK];
	switch_hash_t *plans;         /* name -> mm_plan_t* (Task 7) */
};

static void clean_digits(char *dst, size_t dstlen, const char *src)
{
	size_t di = 0;
	const char *q;
	for (q = src; *q && di < dstlen - 1; q++) {
		if (*q == '+' && di == 0) dst[di++] = '+';
		else if (isdigit((unsigned char)*q)) dst[di++] = (char)*q;
	}
	dst[di] = '\0';
}

static uint64_t num_val(const char *num)
{
	return strtoull(num[0] == '+' ? num + 1 : num, NULL, 10);
}

static switch_status_t dnset_add(mm_dnset_t *s, switch_memory_pool_t *pool,
                                 const char *kind, const char *v1, const char *v2,
                                 char *errbuf, size_t errlen)
{
	if (!strcmp(kind, "number")) {
		switch_core_hash_insert(s->exact, switch_core_strdup(pool, v1), (void *)1);
		s->total++;
	} else if (!strcmp(kind, "prefix")) {
		size_t len = strlen(v1);
		if (len < 1 || len > MM_MAX_PFXLEN) {
			switch_snprintf(errbuf, errlen, "dn prefix '%s' length out of range", v1);
			return SWITCH_STATUS_FALSE;
		}
		if (!s->prefix_by_len[len]) switch_core_hash_init(&s->prefix_by_len[len]);
		switch_core_hash_insert(s->prefix_by_len[len], switch_core_strdup(pool, v1), (void *)1);
		s->total++;
	} else if (!strcmp(kind, "range")) {
		if (s->range_count >= MM_MAX_RANGES) {
			switch_snprintf(errbuf, errlen, "dn-set %s: too many ranges (max %d)", s->name, MM_MAX_RANGES);
			return SWITCH_STATUS_FALSE;
		}
		s->ranges[s->range_count].start = num_val(v1);
		s->ranges[s->range_count].end = num_val(v2);
		if (s->ranges[s->range_count].start > s->ranges[s->range_count].end) {
			switch_snprintf(errbuf, errlen, "dn range %s-%s inverted", v1, v2);
			return SWITCH_STATUS_FALSE;
		}
		s->range_count++;
		s->total++;
	}
	return SWITCH_STATUS_SUCCESS;
}

static int range_cmp(const void *a, const void *b)
{
	const mm_range_t *ra = a, *rb = b;
	if (ra->start < rb->start) return -1;
	if (ra->start > rb->start) return 1;
	return 0;
}

static int dnset_member(mm_dnset_t *s, const char *num)
{
	size_t len = strlen(num);
	size_t l;

	if (switch_core_hash_find(s->exact, num)) return 1;
	for (l = len < MM_MAX_PFXLEN ? len : MM_MAX_PFXLEN; l >= 1; l--) {
		if (s->prefix_by_len[l]) {
			char pfx[MM_MAX_PFXLEN + 1];
			memcpy(pfx, num, l);
			pfx[l] = '\0';
			if (switch_core_hash_find(s->prefix_by_len[l], pfx)) return 1;
		}
	}
	if (s->range_count) {
		uint64_t v = num_val(num);
		int lo = 0, hi = s->range_count - 1;
		while (lo <= hi) {
			int mid = (lo + hi) / 2;
			if (v < s->ranges[mid].start) hi = mid - 1;
			else if (v > s->ranges[mid].end) lo = mid + 1;
			else return 1;
		}
	}
	return 0;
}

static switch_status_t build_dnsets(mm_analysis_t *an, switch_xml_t sets_xml,
                                    char *errbuf, size_t errlen)
{
	switch_xml_t set_xml, dn;

	for (set_xml = switch_xml_child(sets_xml, "local-dn-set"); set_xml; set_xml = set_xml->next) {
		mm_dnset_t *s = switch_core_alloc(an->pool, sizeof(*s));
		const char *name = switch_xml_attr_soft(set_xml, "name");
		const char *plan = switch_xml_attr(set_xml, "plan");
		if (zstr(name)) {
			switch_snprintf(errbuf, errlen, "local-dn-set missing name");
			return SWITCH_STATUS_FALSE;
		}
		switch_set_string(s->name, name);
		switch_set_string(s->plan, plan ? plan : "local");
		switch_core_hash_init(&s->exact);
		for (dn = switch_xml_child(set_xml, "dn"); dn; dn = dn->next) {
			const char *number = switch_xml_attr(dn, "number");
			const char *prefix = switch_xml_attr(dn, "prefix");
			const char *rs = switch_xml_attr(dn, "range-start");
			const char *re_ = switch_xml_attr(dn, "range-end");
			const char *file = switch_xml_attr(dn, "file");
			if (number && dnset_add(s, an->pool, "number", number, NULL, errbuf, errlen) != SWITCH_STATUS_SUCCESS) return SWITCH_STATUS_FALSE;
			if (prefix && dnset_add(s, an->pool, "prefix", prefix, NULL, errbuf, errlen) != SWITCH_STATUS_SUCCESS) return SWITCH_STATUS_FALSE;
			if (rs && re_ && dnset_add(s, an->pool, "range", rs, re_, errbuf, errlen) != SWITCH_STATUS_SUCCESS) return SWITCH_STATUS_FALSE;
			if (file) {
				FILE *f = fopen(file, "r");
				char line[256];
				if (!f) {
					switch_snprintf(errbuf, errlen, "cannot open dn file %s", file);
					return SWITCH_STATUS_FALSE;
				}
				while (fgets(line, sizeof(line), f)) {
					/* skip over-long lines (truncated DN would be a wrong exact-match key) */
					if (strlen(line) == sizeof(line) - 1 && !strchr(line, '\n')) {
						int c; while ((c = fgetc(f)) != EOF && c != '\n') ; /* drain remainder */
						continue;
					}
					char *nl = strpbrk(line, "\r\n");
					if (nl) *nl = '\0';
					if (line[0]) {
						switch_core_hash_insert(s->exact, switch_core_strdup(an->pool, line), (void *)1);
						s->total++;
					}
				}
				fclose(f);
			}
		}
		qsort(s->ranges, s->range_count, sizeof(mm_range_t), range_cmp);
		switch_core_hash_insert(an->dnsets, s->name, s);
		s->next = an->dnset_list;
		an->dnset_list = s;
	}
	return SWITCH_STATUS_SUCCESS;
}

/* Task 6 fills pani_rules/combine/combine_wild/locmap; empty tables here mean
 * resolution falls straight through to call-source, then default. */
static void resolve_location(mm_analysis_t *an, const char *cs, const char *pani,
                             char *out, size_t outlen)
{
	char token[MM_TOK] = "";
	out[0] = '\0';
	if (!zstr(pani) && an->pani_rules) {
		char pbuf[512];
		char *semi, *atype, *e;
		mm_pani_rule_t *rule;
		switch_snprintf(pbuf, sizeof(pbuf), "%s", pani);
		atype = pbuf;
		semi = strchr(pbuf, ';');
		if (semi) *semi++ = '\0';
		while (*atype == ' ') atype++;
		e = atype + strlen(atype);
		while (e > atype && e[-1] == ' ') *--e = '\0';
		rule = switch_core_hash_find(an->pani_rules, atype);
		if (rule && semi) {
			char *tok = semi;
			while (tok) {
				char *next = strchr(tok, ';');
				char *eq;
				if (next) *next++ = '\0';
				while (*tok == ' ') tok++;
				eq = strchr(tok, '=');
				if (eq) {
					*eq++ = '\0';
					if (!strcasecmp(tok, rule->param)) {
						char val[128];
						int vi = 0;
						const char *q;
						for (q = eq; *q && vi < (int)sizeof(val) - 1; q++) {
							if (*q != '"') val[vi++] = *q;
						}
						val[vi] = '\0';
						{
							switch_regex_t *re = NULL;
							int ovec[30];
							int n = switch_regex_perform(val, rule->match, &re, ovec, 30);
							if (n > 0) {
								switch_perform_substitution(re, n, rule->token, val, token, sizeof(token), ovec);
							}
							switch_regex_safe_free(re);
						}
						break;
					}
				}
				tok = next;
			}
		}
	}
	if (token[0] && !zstr(cs)) {
		char key[160];
		const char *loc;
		switch_snprintf(key, sizeof(key), "%s\x1f%s", cs, token);
		loc = an->combine ? switch_core_hash_find(an->combine, key) : NULL;
		if (!loc) loc = an->combine_wild ? switch_core_hash_find(an->combine_wild, cs) : NULL;
		if (loc) {
			switch_snprintf(out, outlen, "%s", loc);
			return;
		}
	}
	/* mandated fallback: call-source alone is the final value */
	if (!zstr(cs)) switch_snprintf(out, outlen, "%s", cs);
}

static void preparse(const char *input, mm_analysis_result_t *res)
{
	char buf[512];
	char *p, *user, *tok;

	switch_snprintf(buf, sizeof(buf), "%s", input ? input : "");
	if ((p = strchr(buf, '@'))) *p = '\0';
	user = buf;
	while (*user == '<' || *user == ' ') user++;
	if (!strncasecmp(user, "sips:", 5)) user += 5;
	else if (!strncasecmp(user, "sip:", 4)) user += 4;
	else if (!strncasecmp(user, "tel:", 4)) user += 4;
	tok = strchr(user, ';');
	if (tok) *tok++ = '\0';
	clean_digits(res->digits, sizeof(res->digits), user);
	while (tok) {
		char *next = strchr(tok, ';');
		if (next) *next++ = '\0';
		if (!strncasecmp(tok, "rn=", 3)) clean_digits(res->lrn, sizeof(res->lrn), tok + 3);
		else if (!strncasecmp(tok, "npdi", 4)) res->npdi = 1;
		tok = next;
	}
}

static void apply_plan(mm_plan_t *plan, int is_called, const char *subject,
                       mm_analysis_result_t *res)
{
	int i;
	for (i = 0; i < plan->rule_count; i++) {
		mm_plan_rule_t *r = &plan->rules[i];
		switch_regex_t *re = NULL;
		int ovec[30];
		int n;
		if (r->dir == 1 && is_called) continue;
		if (r->dir == 2 && !is_called) continue;
		n = switch_regex_perform(subject, r->match, &re, ovec, 30);
		if (n > 0) {
			if (r->has_replace) {
				char sub[MM_NUM];
				memset(sub, 0, sizeof(sub));
				switch_perform_substitution(re, n, r->replace, subject, sub, sizeof(sub), ovec);
				switch_set_string(res->number, sub);
			}
			if (r->category[0]) switch_set_string(res->category, r->category);
			res->rule_index = i;
			switch_regex_safe_free(re);
			return;
		}
		switch_regex_safe_free(re);
	}
}

static int validate_regex(const char *pattern, char *errbuf, size_t errlen)
{
	const char *err = NULL;
	int off = 0;
	switch_regex_t *re = switch_regex_compile(pattern, 0, &err, &off, NULL);
	if (!re) {
		switch_snprintf(errbuf, errlen, "bad regex '%s': %s", pattern, err ? err : "?");
		return -1;
	}
	switch_regex_safe_free(re);
	return 0;
}

static switch_status_t build_plans(mm_analysis_t *an, switch_xml_t na_xml,
								   char *errbuf, size_t errlen)
{
	switch_xml_t plan_xml, rule_xml;

	for (plan_xml = switch_xml_child(na_xml, "plan"); plan_xml; plan_xml = plan_xml->next) {
		mm_plan_t *p = switch_core_alloc(an->pool, sizeof(*p));
		const char *name = switch_xml_attr_soft(plan_xml, "name");
		if (zstr(name)) {
			switch_snprintf(errbuf, errlen, "plan missing name");
			return SWITCH_STATUS_FALSE;
		}
		switch_set_string(p->name, name);
		for (rule_xml = switch_xml_child(plan_xml, "rule"); rule_xml; rule_xml = rule_xml->next) {
			mm_plan_rule_t *r;
			const char *dir = switch_xml_attr_soft(rule_xml, "direction");
			const char *match = switch_xml_attr(rule_xml, "match");
			const char *replace = switch_xml_attr(rule_xml, "replace");
			const char *category = switch_xml_attr(rule_xml, "category");
			if (p->rule_count >= MM_MAX_RULES) {
				switch_snprintf(errbuf, errlen, "plan %s: too many rules (max %d)", name, MM_MAX_RULES);
				return SWITCH_STATUS_FALSE;
			}
			if (zstr(match)) {
				switch_snprintf(errbuf, errlen, "plan %s: rule missing match", name);
				return SWITCH_STATUS_FALSE;
			}
			if (validate_regex(match, errbuf, errlen) != 0) return SWITCH_STATUS_FALSE;
			r = &p->rules[p->rule_count++];
			r->dir = !strcasecmp(dir, "calling") ? 1 : (!strcasecmp(dir, "called") ? 2 : 0);
			switch_set_string(r->match, match);
			if (replace) { switch_set_string(r->replace, replace); r->has_replace = 1; }
			if (category) switch_set_string(r->category, category);
		}
		switch_core_hash_insert(an->plans, p->name, p);
	}
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_analysis_build(switch_xml_t na_xml, switch_memory_pool_t *pool,
                                  mm_analysis_t **out, char *errbuf, size_t errlen)
{
	mm_analysis_t *an = switch_core_alloc(pool, sizeof(*an));
	switch_xml_t node;

	an->pool = pool;
	switch_core_hash_init(&an->dnsets);
	switch_core_hash_init(&an->pani_rules);
	switch_core_hash_init(&an->combine);
	switch_core_hash_init(&an->combine_wild);
	switch_core_hash_init(&an->locmap);
	switch_core_hash_init(&an->plans);
	switch_set_string(an->default_dnset, "default");

	/* set *out early so caller can clean up on partial failure */
	*out = an;

	if ((node = switch_xml_child(na_xml, "location-resolution"))) {
		switch_xml_t d = switch_xml_child(node, "default");
		if (d) {
			const char *ds = switch_xml_attr(d, "dn-set");
			if (ds) switch_set_string(an->default_dnset, ds);
		}
		{
			switch_xml_t x;
			for (x = switch_xml_child(node, "pani-rule"); x; x = x->next) {
				mm_pani_rule_t *r = switch_core_alloc(an->pool, sizeof(*r));
				switch_set_string(r->access_type, switch_xml_attr_soft(x, "access-type"));
				switch_set_string(r->param, switch_xml_attr_soft(x, "param"));
				switch_set_string(r->match, switch_xml_attr_soft(x, "match"));
				switch_set_string(r->token, switch_xml_attr_soft(x, "token"));
				if (zstr(r->access_type) || zstr(r->param) || zstr(r->match) || zstr(r->token)) {
					switch_snprintf(errbuf, errlen, "pani-rule needs access-type, param, match, token");
					return SWITCH_STATUS_FALSE;
				}
				if (validate_regex(r->match, errbuf, errlen) != 0) return SWITCH_STATUS_FALSE;
				switch_core_hash_insert(an->pani_rules, r->access_type, r);
			}
			for (x = switch_xml_child(node, "combine"); x; x = x->next) {
				const char *cs = switch_xml_attr_soft(x, "call-source");
				const char *tokv = switch_xml_attr_soft(x, "token");
				const char *loc = switch_xml_attr_soft(x, "location");
				if (zstr(cs) || zstr(tokv) || zstr(loc)) {
					switch_snprintf(errbuf, errlen, "combine needs call-source, token, location");
					return SWITCH_STATUS_FALSE;
				}
				if (!strcmp(tokv, "*")) {
					switch_core_hash_insert(an->combine_wild, switch_core_strdup(an->pool, cs),
											switch_core_strdup(an->pool, loc));
				} else {
					char key[160];
					switch_snprintf(key, sizeof(key), "%s\x1f%s", cs, tokv);
					switch_core_hash_insert(an->combine, switch_core_strdup(an->pool, key),
											switch_core_strdup(an->pool, loc));
				}
			}
			for (x = switch_xml_child(node, "map"); x; x = x->next) {
				const char *loc = switch_xml_attr_soft(x, "location");
				const char *ds = switch_xml_attr_soft(x, "dn-set");
				if (zstr(loc) || zstr(ds)) {
					switch_snprintf(errbuf, errlen, "map needs location and dn-set");
					return SWITCH_STATUS_FALSE;
				}
				switch_core_hash_insert(an->locmap, switch_core_strdup(an->pool, loc),
										switch_core_strdup(an->pool, ds));
			}
		}
	}
	if ((node = switch_xml_child(na_xml, "local-dn-sets"))) {
		if (build_dnsets(an, node, errbuf, errlen) != SWITCH_STATUS_SUCCESS) return SWITCH_STATUS_FALSE;
	}
	if (build_plans(an, na_xml, errbuf, errlen) != SWITCH_STATUS_SUCCESS) return SWITCH_STATUS_FALSE;
	return SWITCH_STATUS_SUCCESS;
}

switch_status_t mm_analysis_run(mm_analysis_t *an, const char *input, int is_called,
                                const char *call_source, const char *pani,
                                mm_analysis_result_t *res)
{
	const char *subject;
	mm_dnset_t *set;
	mm_plan_t *plan;

	memset(res, 0, sizeof(*res));
	res->rule_index = -1;
	switch_set_string(res->category, "unknown");
	preparse(input, res);
	subject = res->lrn[0] ? res->lrn : res->digits;
	resolve_location(an, call_source, pani, res->location, sizeof(res->location));
	{
		const char *sname = NULL;
		if (res->location[0]) sname = switch_core_hash_find(an->locmap, res->location);
		if (!sname) sname = an->default_dnset;
		switch_set_string(res->dn_set, sname);
		set = switch_core_hash_find(an->dnsets, sname);
	}
	res->member = set ? dnset_member(set, subject) : 0;
	switch_set_string(res->plan, (res->member && set) ? set->plan : "global-dn");
	switch_set_string(res->number, subject);
	plan = switch_core_hash_find(an->plans, res->plan);
	if (plan) apply_plan(plan, is_called, subject, res);
	return SWITCH_STATUS_SUCCESS;
}

void mm_analysis_status(mm_analysis_t *an, switch_stream_handle_t *stream)
{
	mm_dnset_t *s;
	for (s = an->dnset_list; s; s = s->next) {
		stream->write_function(stream, "dn-set %s: %d entries (plan %s)\n", s->name, s->total, s->plan);
	}
	stream->write_function(stream, "default dn-set: %s\n", an->default_dnset);
}

void mm_analysis_destroy(mm_analysis_t *an)
{
	int l;
	mm_dnset_t *s;
	if (!an) return;

	/* destroy dnset prefix hashes and iterate dnset_list */
	for (s = an->dnset_list; s; s = s->next) {
		if (s->exact) switch_core_hash_destroy(&s->exact);
		for (l = 1; l <= MM_MAX_PFXLEN; l++) {
			if (s->prefix_by_len[l]) switch_core_hash_destroy(&s->prefix_by_len[l]);
		}
	}

	/* destroy top-level hashes */
	if (an->dnsets) switch_core_hash_destroy(&an->dnsets);
	if (an->pani_rules) switch_core_hash_destroy(&an->pani_rules);
	if (an->combine) switch_core_hash_destroy(&an->combine);
	if (an->combine_wild) switch_core_hash_destroy(&an->combine_wild);
	if (an->locmap) switch_core_hash_destroy(&an->locmap);
	if (an->plans) switch_core_hash_destroy(&an->plans);
}
