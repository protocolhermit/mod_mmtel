#include "mm_config.h"
#include "mm_redis.h"
#include "mm_analysis.h"
#include <openssl/pem.h>

static struct {
	switch_mutex_t *mutex;
	mm_cfg_gen_t *cur;
} C;

switch_status_t mm_config_init(switch_memory_pool_t *pool)
{
	memset(&C, 0, sizeof(C));
	switch_mutex_init(&C.mutex, SWITCH_MUTEX_NESTED, pool);
	return SWITCH_STATUS_SUCCESS;
}

static void gen_destroy(mm_cfg_gen_t *gen)
{
	switch_memory_pool_t *pool = gen->pool;
	if (gen->analysis) mm_analysis_destroy(gen->analysis);
	mm_stir_cfg_free(&gen->stir);
	switch_core_destroy_memory_pool(&pool);
}

mm_cfg_gen_t *mm_config_acquire(void)
{
	mm_cfg_gen_t *g;
	switch_mutex_lock(C.mutex);
	g = C.cur;
	if (g) g->refs++;
	switch_mutex_unlock(C.mutex);
	return g;
}

void mm_config_release(mm_cfg_gen_t *gen)
{
	int free_it = 0;
	if (!gen) return;
	switch_mutex_lock(C.mutex);
	if (--gen->refs == 0 && gen != C.cur) free_it = 1;
	switch_mutex_unlock(C.mutex);
	if (free_it) gen_destroy(gen);
}

static void parse_settings(switch_xml_t cfg, mm_settings_t *st)
{
	switch_xml_t settings, param;
	st->profile_cache_ttl = 300; st->max_diversions = 5; st->no_reply_timer = 20;
	switch_set_string(st->on_hss_failure, "continue");
	switch_set_string(st->on_ocs_failure, "terminate");
	switch_set_string(st->default_domain, "ims.test");
	switch_set_string(st->redis_host, "127.0.0.1");
	st->redis_port = 6379; st->redis_timeout_ms = 100; st->redis_pool_size = 8;
	switch_set_string(st->redis_prefix, "mmtel");
	st->scscf_gateway[0] = '\0';
	st->cs_gateway[0] = '\0';
	switch_set_string(st->conf_room_prefix, "mmtel-adhoc-");
	st->conf_factory_match[0] = '\0';
	st->stn_sr[0] = '\0';
	st->reverse_stn[0] = '\0';
	st->e_stn_sr[0] = '\0';
	st->eatf = 0;
	switch_set_string(st->node_id, "fs-node-1");
	switch_set_string(st->anchor_media_mode, "full");
	switch_set_string(st->media_mode, "local");
	st->mrfp_gateway[0] = '\0';
	switch_set_string(st->prbt_media_dir, "/opt/mmtel/prbt");
	st->ringback_tone[0] = '\0';
	st->announce_count = 0;
	st->reg_default_expires = 3600;
	st->dialog_count_ttl = 14400;

	if ((settings = switch_xml_child(cfg, "settings"))) {
		for (param = switch_xml_child(settings, "param"); param; param = param->next) {
			const char *name = switch_xml_attr_soft(param, "name");
			const char *val = switch_xml_attr_soft(param, "value");
			if (!strcasecmp(name, "scscf-gateway")) switch_set_string(st->scscf_gateway, val);
			else if (!strcasecmp(name, "cs-gateway")) switch_set_string(st->cs_gateway, val);
			else if (!strcasecmp(name, "profile-cache-ttl")) st->profile_cache_ttl = atoi(val);
			else if (!strcasecmp(name, "max-diversions")) st->max_diversions = atoi(val);
			else if (!strcasecmp(name, "no-reply-timer")) st->no_reply_timer = atoi(val);
			else if (!strcasecmp(name, "on-hss-failure")) switch_set_string(st->on_hss_failure, val);
			else if (!strcasecmp(name, "on-ocs-failure")) switch_set_string(st->on_ocs_failure, val);
			else if (!strcasecmp(name, "default-domain")) switch_set_string(st->default_domain, val);
			else if (!strcasecmp(name, "redis-host")) switch_set_string(st->redis_host, val);
			else if (!strcasecmp(name, "redis-port")) st->redis_port = atoi(val);
			else if (!strcasecmp(name, "redis-timeout-ms")) st->redis_timeout_ms = atoi(val);
			else if (!strcasecmp(name, "redis-pool-size")) st->redis_pool_size = atoi(val);
			else if (!strcasecmp(name, "redis-key-prefix")) switch_set_string(st->redis_prefix, val);
			else if (!strcasecmp(name, "stn-sr")) switch_set_string(st->stn_sr, val);
			else if (!strcasecmp(name, "reverse-stn")) switch_set_string(st->reverse_stn, val);
			else if (!strcasecmp(name, "e-stn-sr")) switch_set_string(st->e_stn_sr, val);
			else if (!strcasecmp(name, "eatf")) st->eatf = switch_true(val);
			else if (!strcasecmp(name, "node-id")) switch_set_string(st->node_id, val);
			else if (!strcasecmp(name, "anchor-media-mode")) switch_set_string(st->anchor_media_mode, val);
		}
	}

	{
		switch_xml_t conf = switch_xml_child(cfg, "conference"), p;
		if (conf) {
			const char *f = switch_xml_attr_soft(conf, "factory-uri-match");
			if (!zstr(f)) switch_set_string(st->conf_factory_match, f);
			for (p = switch_xml_child(conf, "param"); p; p = p->next) {
				if (!strcasecmp(switch_xml_attr_soft(p, "name"), "room-prefix"))
					switch_set_string(st->conf_room_prefix, switch_xml_attr_soft(p, "value"));
			}
		}
	}
	{
		switch_xml_t media = switch_xml_child(cfg, "media"), a, rb, p;
		if (media) {
			const char *m = switch_xml_attr_soft(media, "mode");
			if (!zstr(m)) switch_set_string(st->media_mode, m);
			for (p = switch_xml_child(media, "param"); p; p = p->next) {
				const char *n = switch_xml_attr_soft(p, "name");
				const char *v = switch_xml_attr_soft(p, "value");
				if (!strcasecmp(n, "mrfp-gateway")) switch_set_string(st->mrfp_gateway, v);
				else if (!strcasecmp(n, "prbt-media-dir")) switch_set_string(st->prbt_media_dir, v);
			}
			{
				switch_xml_t anns = switch_xml_child(media, "announcements");
				if (anns) {
					for (a = switch_xml_child(anns, "announce"); a && st->announce_count < 8; a = a->next) {
						switch_set_string(st->announce[st->announce_count].id, switch_xml_attr_soft(a, "id"));
						switch_set_string(st->announce[st->announce_count].file, switch_xml_attr_soft(a, "file"));
						st->announce_count++;
					}
					if (a)   /* loop stopped at the cap with entries remaining */
						switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
										  "mmtel: more than 8 <announce> entries; extras ignored\n");
				}
			}
			if ((rb = switch_xml_child(media, "ringback")))
				switch_set_string(st->ringback_tone, switch_xml_attr_soft(rb, "tone"));
		}
	}
	{
		switch_xml_t reg = switch_xml_child(cfg, "registration"), p;
		if (reg) for (p = switch_xml_child(reg, "param"); p; p = p->next) {
			const char *n = switch_xml_attr_soft(p, "name"), *v = switch_xml_attr_soft(p, "value");
			if (!strcasecmp(n, "reg-default-expires")) st->reg_default_expires = atoi(v);
			else if (!strcasecmp(n, "dialog-count-ttl")) st->dialog_count_ttl = atoi(v);
		}
	}
}

static void parse_seed_list(switch_xml_t parent, mm_redis_node_t *nodes, int *count, int max)
{
	switch_xml_t n;
	*count = 0;
	if (!parent) return;
	for (n = switch_xml_child(parent, "node"); n && *count < max; n = n->next) {
		const char *h = switch_xml_attr_soft(n, "host");
		const char *p = switch_xml_attr_soft(n, "port");
		if (zstr(h)) continue;
		switch_snprintf(nodes[*count].host, sizeof(nodes[*count].host), "%s", h);
		nodes[*count].port = zstr(p) ? 6379 : atoi(p);
		(*count)++;
	}
}

void mm_config_parse_ha(switch_xml_t cfg, mm_redis_ha_cfg_t *ha)
{
	switch_xml_t hx;
	memset(ha, 0, sizeof(*ha));
	ha->failover_threshold = 3;
	ha->failback_probe_secs = 10;
	if (!cfg || !(hx = switch_xml_child(cfg, "ha"))) return;

	ha->cluster = !strcasecmp(switch_xml_attr_soft(hx, "redis-cluster"), "true");
	{
		const char *ft = switch_xml_attr_soft(hx, "failover-threshold");
		const char *fp = switch_xml_attr_soft(hx, "failback-probe-secs");
		if (!zstr(ft)) ha->failover_threshold = atoi(ft);
		if (!zstr(fp)) ha->failback_probe_secs = atoi(fp);
	}
	parse_seed_list(switch_xml_child(hx, "primary"), ha->primary, &ha->primary_count, MM_REDIS_SEED_MAX);
	parse_seed_list(switch_xml_child(hx, "dr"),      ha->dr,      &ha->dr_count,      MM_REDIS_SEED_MAX);

	/* Guard: cluster requested but no primary seeds — fall back to single-endpoint. */
	if (ha->cluster && ha->primary_count == 0) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"mmtel: <ha redis-cluster=\"true\"> has no <primary> nodes; using single-endpoint\n");
		ha->cluster = 0;
	}
}

static switch_status_t build_analysis(switch_xml_t cfg, mm_cfg_gen_t *gen,
									  char *errbuf, size_t errlen)
{
	(void)cfg;   /* <number-analysis> XML walk removed; config now comes from DB via na_dsn */
	gen->analysis = NULL;
	if (zstr(gen->na_dsn)) return SWITCH_STATUS_SUCCESS;
	return mm_analysis_build(gen->na_dsn, gen->pool, &gen->analysis, errbuf, errlen);
}

static int cfg_validate_regex(const char *pattern, char *errbuf, size_t errlen)
{
	const char *err = NULL; int off = 0;
	switch_regex_t *re = switch_regex_compile(pattern, 0, &err, &off, NULL);
	if (!re) { switch_snprintf(errbuf, errlen, "bad regex '%s': %s", pattern, err ? err : "?"); return -1; }
	switch_regex_safe_free(re);
	return 0;
}

static switch_status_t parse_identity(switch_xml_t cfg, mm_identity_t *id, char *errbuf, size_t errlen)
{
	switch_xml_t idn, wcs, w, res, lnp, en, m;

	memset(id, 0, sizeof(*id));
	switch_set_string(id->resolve_mode, "local");
	if (!(idn = switch_xml_child(cfg, "identity"))) return SWITCH_STATUS_SUCCESS;

	if ((wcs = switch_xml_child(idn, "wildcards"))) {
		for (w = switch_xml_child(wcs, "wildcard"); w; w = w->next) {
			const char *match = switch_xml_attr_soft(w, "match");
			const char *impu  = switch_xml_attr_soft(w, "impu");
			if (zstr(match) || zstr(impu)) continue;
			if (cfg_validate_regex(match, errbuf, errlen) != 0) return SWITCH_STATUS_FALSE;
			if (id->wildcard_count >= MM_WILDCARD_MAX) {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
								  "mmtel: more than %d <wildcard> entries; extras ignored\n", MM_WILDCARD_MAX);
				break;
			}
			switch_set_string(id->wildcards[id->wildcard_count].match, match);
			switch_set_string(id->wildcards[id->wildcard_count].impu, impu);
			id->wildcard_count++;
		}
	}

	if ((res = switch_xml_child(idn, "resolve"))) {
		switch_xml_t p;
		const char *mode = switch_xml_attr_soft(res, "mode");
		if (!zstr(mode)) switch_set_string(id->resolve_mode, mode);
		for (p = switch_xml_child(res, "param"); p; p = p->next) {
			if (!strcasecmp(switch_xml_attr_soft(p, "name"), "external-gateway"))
				switch_set_string(id->external_gateway, switch_xml_attr_soft(p, "value"));
		}
		if ((lnp = switch_xml_child(res, "lnp"))) {
			id->lnp_enabled = switch_true(switch_xml_attr_soft(lnp, "enabled"));
			switch_set_string(id->lnp_trig_cat, switch_xml_attr_soft(lnp, "trigger-categories"));
			switch_set_string(id->lnp_trig_prefix, switch_xml_attr_soft(lnp, "trigger-prefix"));
			for (m = switch_xml_child(lnp, "map"); m; m = m->next) {
				if (id->lnp_count >= MM_RESOLVE_MAP_MAX) {
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
									  "mmtel: more than %d <lnp><map> entries; extras ignored\n", MM_RESOLVE_MAP_MAX);
					break;
				}
				switch_set_string(id->lnp_map[id->lnp_count].e164, switch_xml_attr_soft(m, "e164"));
				switch_set_string(id->lnp_map[id->lnp_count].rn,   switch_xml_attr_soft(m, "rn"));
				id->lnp_count++;
			}
		}
		if ((en = switch_xml_child(res, "enum"))) {
			id->enum_enabled = switch_true(switch_xml_attr_soft(en, "enabled"));
			switch_set_string(id->enum_trig_cat, switch_xml_attr_soft(en, "trigger-categories"));
			switch_set_string(id->enum_trig_prefix, switch_xml_attr_soft(en, "trigger-prefix"));
			for (m = switch_xml_child(en, "map"); m; m = m->next) {
				if (id->enum_count >= MM_RESOLVE_MAP_MAX) {
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
									  "mmtel: more than %d <enum><map> entries; extras ignored\n", MM_RESOLVE_MAP_MAX);
					break;
				}
				switch_set_string(id->enum_map[id->enum_count].e164, switch_xml_attr_soft(m, "e164"));
				switch_set_string(id->enum_map[id->enum_count].uri,  switch_xml_attr_soft(m, "uri"));
				id->enum_count++;
			}
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

static void load_trust_dir(mm_stir_cfg_t *s, const char *dir, switch_memory_pool_t *pool)
{
	switch_dir_t *d; char de[512]; const char *fn;
	/* ponytail: APR dir open requires a valid pool; NULL crashes inside apr_dir_open */
	if (zstr(dir) || switch_dir_open(&d, dir, pool) != SWITCH_STATUS_SUCCESS) return;
	s->vs_store = X509_STORE_new();
	while ((fn = switch_dir_next_file(d, de, sizeof(de)))) {
		char path[1024]; FILE *f; X509 *ca;
		if (fn[0] == '.') continue;
		switch_snprintf(path, sizeof(path), "%s%s%s", dir, SWITCH_PATH_SEPARATOR, fn);
		if (!(f = fopen(path, "r"))) continue;
		ca = PEM_read_X509(f, NULL, NULL, NULL); fclose(f);
		if (ca) { X509_STORE_add_cert(s->vs_store, ca); X509_free(ca); }
	}
	switch_dir_close(d);
}

static EVP_PKEY *load_ec_key(const char *path)
{
	FILE *f; EVP_PKEY *k = NULL;
	if (zstr(path) || !(f = fopen(path, "r"))) return NULL;
	k = PEM_read_PrivateKey(f, NULL, NULL, NULL); fclose(f);
	return k;   /* caller warns if NULL */
}

static X509 *load_cert_file(const char *path)
{
	FILE *f; X509 *c = NULL;
	if (zstr(path) || !(f = fopen(path, "r"))) return NULL;
	c = PEM_read_X509(f, NULL, NULL, NULL); fclose(f);
	return c;
}

static void parse_stir(switch_xml_t cfg, mm_stir_cfg_t *s, switch_memory_pool_t *pool)
{
	switch_xml_t st, as, vs, sp, c, p;
	memset(s, 0, sizeof(*s));
	switch_set_string(s->mode, "local");
	s->cert_cache_ttl = 3600;
	s->vs_iat_freshness = 60;
	switch_set_string(s->as_attest, "A");
	if (!(st = switch_xml_child(cfg, "stir"))) return;
	s->configured = 1;
	if (*switch_xml_attr_soft(st, "mode")) switch_set_string(s->mode, switch_xml_attr_soft(st, "mode"));
	for (p = switch_xml_child(st, "param"); p; p = p->next) {
		if (!strcasecmp(switch_xml_attr_soft(p, "name"), "cert-cache-ttl"))
			s->cert_cache_ttl = atoi(switch_xml_attr_soft(p, "value"));
	}
	if ((as = switch_xml_child(st, "as"))) {
		s->as_enabled = switch_true(switch_xml_attr_soft(as, "enabled"));
		if (*switch_xml_attr_soft(as, "attest")) switch_set_string(s->as_attest, switch_xml_attr_soft(as, "attest"));
		switch_set_string(s->as_x5u, switch_xml_attr_soft(as, "x5u"));
		if (s->as_enabled) {
			s->as_key = load_ec_key(switch_xml_attr_soft(as, "signing-key"));
			if (!s->as_key)
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
					"MM_STIR as signing-key not loadable (%s) — signing disabled\n",
					switch_xml_attr_soft(as, "signing-key"));
		}
	}
	if ((vs = switch_xml_child(st, "vs"))) {
		s->vs_enabled = switch_true(switch_xml_attr_soft(vs, "enabled"));
		if (*switch_xml_attr_soft(vs, "iat-freshness")) s->vs_iat_freshness = atoi(switch_xml_attr_soft(vs, "iat-freshness"));
		load_trust_dir(s, switch_xml_attr_soft(vs, "trust-store"), pool);
		for (c = switch_xml_child(vs, "cert"); c && s->vs_cert_count < MM_STIR_CERT_MAX; c = c->next) {
			X509 *cert = load_cert_file(switch_xml_attr_soft(c, "file"));
			if (cert) {
				switch_set_string(s->vs_certs[s->vs_cert_count].x5u, switch_xml_attr_soft(c, "x5u"));
				s->vs_certs[s->vs_cert_count].cert = cert;
				s->vs_cert_count++;
			}
		}
		if (s->vs_enabled && !s->vs_store)
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
				"MM_STIR vs enabled with no trust-store: incoming certs trusted from operator-pinned "
				"<cert> only (no chain validation), Redis cert cache disabled\n");
	}
	if ((sp = switch_xml_child(st, "spam"))) {
		s->spam_configured = 1;
		s->spam_threshold = atoi(switch_xml_attr_soft(sp, "threshold"));
		switch_set_string(s->spam_action, *switch_xml_attr_soft(sp, "action") ? switch_xml_attr_soft(sp, "action") : "voicemail");
		switch_set_string(s->spam_target, switch_xml_attr_soft(sp, "target"));
		switch_set_string(s->spam_announce_id, switch_xml_attr_soft(sp, "announce-id"));
	}
}

void mm_stir_cfg_free(mm_stir_cfg_t *s)   /* called from gen_destroy */
{
	int i;
	if (!s) return;
	if (s->as_key) { EVP_PKEY_free(s->as_key); s->as_key = NULL; }
	if (s->vs_store) { X509_STORE_free(s->vs_store); s->vs_store = NULL; }
	for (i = 0; i < s->vs_cert_count; i++)
		if (s->vs_certs[i].cert) { X509_free(s->vs_certs[i].cert); s->vs_certs[i].cert = NULL; }
	s->vs_cert_count = 0;
}

static void parse_emergency(switch_xml_t cfg, mm_emerg_cfg_t *e)
{
	switch_xml_t em, pr, n, ns;
	memset(e, 0, sizeof(*e));
	switch_set_string(e->urn_prefix, "urn:service:sos");
	e->charge = 0;               /* default: emergency un-charged */
	e->mps_bypass_barring = 1;

	if ((em = switch_xml_child(cfg, "emergency"))) {
		const char *up = switch_xml_attr_soft(em, "service-urn-prefix");
		const char *mv = switch_xml_attr_soft(em, "upstream-marker-var");
		const char *ch = switch_xml_attr_soft(em, "charge");
		e->configured = 1;
		if (!zstr(up)) switch_set_string(e->urn_prefix, up);
		if (!zstr(mv)) switch_set_string(e->marker_var, mv);
		e->charge = switch_true(ch);
		for (n = switch_xml_child(em, "number"); n && e->number_count < MM_EMERG_NUM_MAX; n = n->next) {
			const char *d = switch_xml_txt(n);
			if (!zstr(d)) switch_set_string(e->numbers[e->number_count++], d);
		}
	}
	if ((pr = switch_xml_child(cfg, "priority"))) {
		e->mps_configured = 1;
		e->mps_bypass_barring = switch_true(switch_xml_attr_soft(pr, "bypass-barring"));
		e->mps_bypass_charging_deny = switch_true(switch_xml_attr_soft(pr, "bypass-charging-deny"));
		for (ns = switch_xml_child(pr, "namespace"); ns && e->mps_ns_count < MM_MPS_NS_MAX; ns = ns->next) {
			const char *nm = switch_xml_attr_soft(ns, "name");
			if (!zstr(nm)) switch_set_string(e->mps_ns[e->mps_ns_count++], nm);
		}
	}
}

static void parse_roaming(switch_xml_t cfg, mm_roam_cfg_t *r)
{
	switch_xml_t rm, v;
	memset(r, 0, sizeof(*r));
	switch_set_string(r->mode, "local");
	switch_set_string(r->default_policy, "home");
	if ((rm = switch_xml_child(cfg, "roaming"))) {
		const char *mode = switch_xml_attr_soft(rm, "mode");
		const char *home = switch_xml_attr_soft(rm, "home-network-id");
		const char *def  = switch_xml_attr_soft(rm, "default-policy");
		r->configured = 1;
		if (!zstr(mode)) switch_set_string(r->mode, mode);
		if (!zstr(home)) switch_set_string(r->home_network_id, home);
		if (!zstr(def))  switch_set_string(r->default_policy, def);
		for (v = switch_xml_child(rm, "visited"); v && r->entry_count < MM_ROAM_MAX; v = v->next) {
			const char *m  = switch_xml_attr_soft(v, "match");
			const char *p  = switch_xml_attr_soft(v, "policy");
			const char *rt = switch_xml_attr_soft(v, "route");
			const char *an = switch_xml_attr_soft(v, "anchor");
			if (zstr(m)) continue;
			switch_set_string(r->entries[r->entry_count].match, m);
			switch_set_string(r->entries[r->entry_count].policy, zstr(p) ? "home" : p);
			if (!zstr(rt)) switch_set_string(r->entries[r->entry_count].route, rt);
			r->entries[r->entry_count].anchor = switch_true(an);
			r->entry_count++;
		}
	}
}

static void parse_ics(switch_xml_t cfg, mm_ics_cfg_t *i)
{
	switch_xml_t ix, p;
	memset(i, 0, sizeof(*i));
	if (!(ix = switch_xml_child(cfg, "ics"))) return;   /* absent -> inert */
	i->configured = 1;
	for (p = switch_xml_child(ix, "param"); p; p = p->next) {
		const char *n = switch_xml_attr_soft(p, "name"), *v = switch_xml_attr_soft(p, "value");
		if (!strcasecmp(n, "msc-server-trunk")) switch_set_string(i->msc_server_trunk, v);
	}
}

static void parse_lawful(switch_xml_t cfg, mm_li_cfg_t *l)
{
    switch_xml_t li, p, ep;
    memset(l, 0, sizeof(*l));
    switch_set_string(l->mode, "local");
    if (!(li = switch_xml_child(cfg, "lawful-intercept"))) return;   /* absent -> inert */
    l->configured = 1;
    {
        const char *m = switch_xml_attr_soft(li, "mode");
        if (!zstr(m)) switch_set_string(l->mode, m);
    }
    for (p = switch_xml_child(li, "param"); p; p = p->next) {
        const char *nm = switch_xml_attr_soft(p, "name");
        const char *v  = switch_xml_attr_soft(p, "value");
        if (!strcasecmp(nm, "iri-sink"))     switch_set_string(l->iri_sink, v);
        else if (!strcasecmp(nm, "cc-sink")) switch_set_string(l->cc_sink, v);
    }
    for (ep = switch_xml_child(li, "endpoint"); ep && l->endpoint_count < MM_LI_EP_MAX; ep = ep->next) {
        const char *nm = switch_xml_attr_soft(ep, "name");
        if (zstr(nm)) continue;
        switch_set_string(l->endpoints[l->endpoint_count].name, nm);
        switch_set_string(l->endpoints[l->endpoint_count].x2, switch_xml_attr_soft(ep, "x2"));
        switch_set_string(l->endpoints[l->endpoint_count].x3, switch_xml_attr_soft(ep, "x3"));
        l->endpoint_count++;
    }
}

static void parse_imssf(switch_xml_t cfg, mm_imssf_cfg_t *m)
{
	switch_xml_t im, t, p;
	memset(m, 0, sizeof(*m));
	if (!(im = switch_xml_child(cfg, "im-ssf"))) return;   /* absent -> inert */
	m->configured = 1;
	m->enabled = switch_true(switch_xml_attr_soft(im, "enabled"));
	for (t = switch_xml_child(im, "trigger"); t; t = t->next) {
		const char *dp = switch_xml_attr_soft(t, "dp");
		if      (!strcasecmp(dp, "setup"))      m->arm[0] = 1;
		else if (!strcasecmp(dp, "answer"))     m->arm[1] = 1;
		else if (!strcasecmp(dp, "disconnect")) m->arm[2] = 1;
		else if (!strcasecmp(dp, "ss"))         m->arm[3] = 1;
	}
	for (p = switch_xml_child(im, "param"); p; p = p->next) {
		if (!strcasecmp(switch_xml_attr_soft(p, "name"), "require-subscription"))
			m->require_subscription = switch_true(switch_xml_attr_soft(p, "value"));
	}
}

switch_status_t mm_config_load_and_swap(int startup, char *errbuf, size_t errlen)
{
	switch_xml_t xml = NULL, cfg = NULL;
	char *ser = NULL;
	char *redis_copy = NULL;
	const char *source = "xml";
	switch_memory_pool_t *pool = NULL;
	mm_cfg_gen_t *gen, *old;

	errbuf[0] = '\0';
	if ((xml = switch_xml_open_cfg("mmtel.conf", &cfg, NULL))) {
		ser = switch_xml_toxml(cfg, SWITCH_FALSE);
	} else if (startup) {
		char key[128];
		switch_snprintf(key, sizeof(key), "%s:config:xml", mm_redis_prefix());
		if (mm_redis_get(key, &redis_copy) == SWITCH_STATUS_SUCCESS) {
			cfg = switch_xml_parse_str_dynamic(redis_copy, SWITCH_TRUE);
			switch_safe_free(redis_copy);
			source = "redis";
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
							  "mmtel: config source unavailable, loaded last good config from redis cache\n");
		} else {
			switch_safe_free(redis_copy);
		}
	}
	if (!cfg) {
		switch_snprintf(errbuf, errlen, "cannot open mmtel.conf%s",
						startup ? " and no redis cache" : "");
		return SWITCH_STATUS_FALSE;
	}

	/* build fully, then swap: everything below validates into a side generation */
	switch_core_new_memory_pool(&pool);
	gen = switch_core_alloc(pool, sizeof(*gen));
	gen->pool = pool;
	gen->refs = 1;                    /* the "current" reference */
	switch_set_string(gen->source, source);
	parse_settings(cfg, &gen->st);
	if (zstr(gen->st.scscf_gateway)) {
		switch_snprintf(errbuf, errlen, "missing required param scscf-gateway");
		goto fail;
	}
	{
		switch_xml_t na = switch_xml_child(cfg, "number-analysis");
		switch_xml_t db = na ? switch_xml_child(na, "db") : NULL;
		const char *dsn = db ? switch_xml_attr(db, "dsn") : NULL;
		const char *poll = db ? switch_xml_attr(db, "poll-interval") : NULL;
		const char *deb  = db ? switch_xml_attr(db, "debounce-ms") : NULL;
		const char *chan = db ? switch_xml_attr(db, "channel") : NULL;

		if (na && zstr(dsn)) {
			switch_snprintf(errbuf, errlen,
			                "<number-analysis> needs a <db dsn=\"...\"/> element");
			goto fail;
		}
		if (!zstr(dsn))
			switch_copy_string(gen->na_dsn, dsn, sizeof(gen->na_dsn));

		/* Defaults are the spec's: a 30s safety-net poll and a 1s debounce.
		 * poll-interval="0" turns polling off, which is only ever right in a
		 * test rig -- it removes the mechanism that bounds staleness. */
		gen->na_poll_secs  = zstr(poll) ? 30   : atoi(poll);
		gen->na_debounce_ms = zstr(deb) ? 1000 : atoi(deb);
		if (gen->na_poll_secs   < 0) gen->na_poll_secs = 30;
		if (gen->na_debounce_ms < 0) gen->na_debounce_ms = 1000;
		switch_copy_string(gen->na_channel,
		                   zstr(chan) ? "mmtel:na:invalidate" : chan,
		                   sizeof(gen->na_channel));
	}
	if (build_analysis(cfg, gen, errbuf, errlen) != SWITCH_STATUS_SUCCESS) goto fail;
	if (parse_identity(cfg, &gen->identity, errbuf, errlen) != SWITCH_STATUS_SUCCESS) goto fail;
	parse_emergency(cfg, &gen->emerg);
	parse_stir(cfg, &gen->stir, gen->pool);
	parse_roaming(cfg, &gen->roam);
	parse_lawful(cfg, &gen->li);
	parse_imssf(cfg, &gen->imssf);
	parse_ics(cfg, &gen->ics);

	/* atomic cutover: single pointer store under the mutex */
	switch_mutex_lock(C.mutex);
	old = C.cur;
	C.cur = gen;
	switch_mutex_unlock(C.mutex);
	if (old) mm_config_release(old);

	/* only after the new generation is live: refresh the redis config cache */
	if (ser) {
		char key[128];
		switch_snprintf(key, sizeof(key), "%s:config:xml", mm_redis_prefix());
		mm_redis_del(key);
		mm_redis_setex(key, 0, ser);
	}
	switch_safe_free(ser);
	if (xml) switch_xml_free(xml); else switch_xml_free(cfg);
	return SWITCH_STATUS_SUCCESS;

fail:
	if (gen && gen->analysis) mm_analysis_destroy(gen->analysis);
	if (gen) mm_stir_cfg_free(&gen->stir);
	switch_core_destroy_memory_pool(&pool);
	switch_safe_free(ser);
	if (xml) switch_xml_free(xml); else switch_xml_free(cfg);
	return SWITCH_STATUS_FALSE;
}

void mm_config_shutdown(void)
{
	switch_mutex_lock(C.mutex);
	if (C.cur) {
		mm_cfg_gen_t *g = C.cur;
		C.cur = NULL;
		if (--g->refs == 0) { switch_mutex_unlock(C.mutex); gen_destroy(g); return; }
	}
	switch_mutex_unlock(C.mutex);
}
