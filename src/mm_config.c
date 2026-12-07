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

#include "mm_config.h"
#include "mm_redis.h"
#include "mm_analysis.h"
#include "mm_cfg_db.h"
#include "mm_cfg_blob.h"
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

/* Reads as one declaration of intent: every field states its default at the
 * point it is read, rather than the XML path's set-all-defaults-then-override.
 * The redis-* fields are deliberately absent -- they are bootstrap-only now
 * and mod_mmtel.c reads them straight from mmtel.conf before this runs. */
static switch_status_t load_settings(const mm_cfg_rows_t *r, mm_settings_t *st,
                                     char *errbuf, size_t errlen)
{
	uint32_t i;

	memset(st, 0, sizeof(*st));

	switch_copy_string(st->scscf_gateway,
	                   mm_cfg_str(r, "settings", "scscf-gateway", ""),
	                   sizeof(st->scscf_gateway));
	switch_copy_string(st->cs_gateway,
	                   mm_cfg_str(r, "settings", "cs-gateway", ""),
	                   sizeof(st->cs_gateway));
	st->profile_cache_ttl = mm_cfg_int(r, "settings", "profile-cache-ttl", 300);
	st->max_diversions    = mm_cfg_int(r, "settings", "max-diversions", 5);
	st->no_reply_timer    = mm_cfg_int(r, "settings", "no-reply-timer", 20);
	st->ccbs_recall_window = mm_cfg_int(r, "settings", "ccbs-recall-window", 3600);
	switch_copy_string(st->on_hss_failure,
	                   mm_cfg_str(r, "settings", "on-hss-failure", "continue"),
	                   sizeof(st->on_hss_failure));
	switch_copy_string(st->on_ocs_failure,
	                   mm_cfg_str(r, "settings", "on-ocs-failure", "terminate"),
	                   sizeof(st->on_ocs_failure));
	switch_copy_string(st->default_domain,
	                   mm_cfg_str(r, "settings", "default-domain", "ims.test"),
	                   sizeof(st->default_domain));
	switch_copy_string(st->stn_sr,
	                   mm_cfg_str(r, "settings", "stn-sr", ""), sizeof(st->stn_sr));
	switch_copy_string(st->reverse_stn,
	                   mm_cfg_str(r, "settings", "reverse-stn", ""), sizeof(st->reverse_stn));
	switch_copy_string(st->e_stn_sr,
	                   mm_cfg_str(r, "settings", "e-stn-sr", ""), sizeof(st->e_stn_sr));
	st->eatf = mm_cfg_bool(r, "settings", "eatf", 0);
	switch_copy_string(st->node_id,
	                   mm_cfg_str(r, "settings", "node-id", "fs-node-1"),
	                   sizeof(st->node_id));
	switch_copy_string(st->anchor_media_mode,
	                   mm_cfg_str(r, "settings", "anchor-media-mode", "full"),
	                   sizeof(st->anchor_media_mode));

	/* The redis-* members of mm_settings_t stay populated so `mmtel status`
	 * and anything else reading them keeps working; the values come from the
	 * same bootstrap defaults mod_mmtel.c uses. */
	switch_copy_string(st->redis_host, "127.0.0.1", sizeof(st->redis_host));
	st->redis_port = 6379;
	st->redis_timeout_ms = 100;
	st->redis_pool_size = 8;
	switch_copy_string(st->redis_prefix, "mmtel", sizeof(st->redis_prefix));

	/* conference */
	switch_copy_string(st->conf_factory_match,
	                   mm_cfg_str(r, "conference", "factory-uri-match", ""),
	                   sizeof(st->conf_factory_match));
	switch_copy_string(st->conf_room_prefix,
	                   mm_cfg_str(r, "conference", "room-prefix", "mmtel-adhoc-"),
	                   sizeof(st->conf_room_prefix));

	/* media */
	switch_copy_string(st->media_mode,
	                   mm_cfg_str(r, "media", "mode", "local"), sizeof(st->media_mode));
	switch_copy_string(st->mrfp_gateway,
	                   mm_cfg_str(r, "media", "mrfp-gateway", ""), sizeof(st->mrfp_gateway));
	switch_copy_string(st->prbt_media_dir,
	                   mm_cfg_str(r, "media", "prbt-media-dir", "/opt/mmtel/prbt"),
	                   sizeof(st->prbt_media_dir));
	switch_copy_string(st->hook_media_dir,
	                   mm_cfg_str(r, "media", "hook-media-dir", st->prbt_media_dir),
	                   sizeof(st->hook_media_dir));
	switch_copy_string(st->ringback_tone,
	                   mm_cfg_str(r, "media", "ringback.tone", ""),
	                   sizeof(st->ringback_tone));

	if (mm_cfg_list_cap(r, MM_CFG_LIST_ANNOUNCEMENT, 8, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	for (i = 0; i < r->list_count[MM_CFG_LIST_ANNOUNCEMENT]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_ANNOUNCEMENT][i];
		switch_copy_string(st->announce[i].id,   row->col[0], sizeof(st->announce[i].id));
		switch_copy_string(st->announce[i].file, row->col[1], sizeof(st->announce[i].file));
		st->announce_count++;
	}

	/* registration */
	st->reg_default_expires = mm_cfg_int(r, "registration", "reg-default-expires", 3600);
	st->dialog_count_ttl    = mm_cfg_int(r, "registration", "dialog-count-ttl", 14400);

	return SWITCH_STATUS_SUCCESS;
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

static switch_status_t load_identity(const mm_cfg_rows_t *r, mm_identity_t *id,
                                     char *errbuf, size_t errlen)
{
	uint32_t i;
	memset(id, 0, sizeof(*id));

	switch_copy_string(id->resolve_mode,
	                   mm_cfg_str(r, "identity", "resolve.mode", "local"),
	                   sizeof(id->resolve_mode));
	switch_copy_string(id->external_gateway,
	                   mm_cfg_str(r, "identity", "resolve.external-gateway", ""),
	                   sizeof(id->external_gateway));

	if (mm_cfg_list_cap(r, MM_CFG_LIST_WILDCARD, MM_WILDCARD_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	/* Rows arrive ORDER BY seq; mm_identity.c takes the first matching
	 * wildcard, so this array order is the collapse policy. */
	for (i = 0; i < r->list_count[MM_CFG_LIST_WILDCARD]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_WILDCARD][i];
		if (zstr(row->col[0]) || zstr(row->col[1])) continue;
		if (cfg_validate_regex(row->col[0], errbuf, errlen) != 0)
			return SWITCH_STATUS_FALSE;
		switch_copy_string(id->wildcards[id->wildcard_count].match, row->col[0],
		                   sizeof(id->wildcards[id->wildcard_count].match));
		switch_copy_string(id->wildcards[id->wildcard_count].impu, row->col[1],
		                   sizeof(id->wildcards[id->wildcard_count].impu));
		id->wildcard_count++;
	}

	id->lnp_enabled = mm_cfg_bool(r, "identity", "lnp.enabled", 0);
	switch_copy_string(id->lnp_trig_cat,
	                   mm_cfg_str(r, "identity", "lnp.trigger-categories", ""),
	                   sizeof(id->lnp_trig_cat));
	switch_copy_string(id->lnp_trig_prefix,
	                   mm_cfg_str(r, "identity", "lnp.trigger-prefix", ""),
	                   sizeof(id->lnp_trig_prefix));

	if (mm_cfg_list_cap(r, MM_CFG_LIST_LNP_MAP, MM_RESOLVE_MAP_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	for (i = 0; i < r->list_count[MM_CFG_LIST_LNP_MAP]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_LNP_MAP][i];
		switch_copy_string(id->lnp_map[i].e164, row->col[0], sizeof(id->lnp_map[i].e164));
		switch_copy_string(id->lnp_map[i].rn,   row->col[1], sizeof(id->lnp_map[i].rn));
		id->lnp_count++;
	}

	id->orig_lnp_enabled = mm_cfg_bool(r, "identity", "lnp.orig-enabled", 0);
	switch_copy_string(id->orig_lnp_trig_cat,
	                   mm_cfg_str(r, "identity", "lnp.orig-trigger-categories", ""),
	                   sizeof(id->orig_lnp_trig_cat));
	switch_copy_string(id->orig_lnp_trig_prefix,
	                   mm_cfg_str(r, "identity", "lnp.orig-trigger-prefix", ""),
	                   sizeof(id->orig_lnp_trig_prefix));
	id->orig_lnp_splice_ruri = mm_cfg_bool(r, "identity", "lnp.orig-splice-ruri", 0);

	id->enum_enabled = mm_cfg_bool(r, "identity", "enum.enabled", 0);
	switch_copy_string(id->enum_trig_cat,
	                   mm_cfg_str(r, "identity", "enum.trigger-categories", ""),
	                   sizeof(id->enum_trig_cat));
	switch_copy_string(id->enum_trig_prefix,
	                   mm_cfg_str(r, "identity", "enum.trigger-prefix", ""),
	                   sizeof(id->enum_trig_prefix));

	if (mm_cfg_list_cap(r, MM_CFG_LIST_ENUM_MAP, MM_RESOLVE_MAP_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	for (i = 0; i < r->list_count[MM_CFG_LIST_ENUM_MAP]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_ENUM_MAP][i];
		switch_copy_string(id->enum_map[i].e164, row->col[0], sizeof(id->enum_map[i].e164));
		switch_copy_string(id->enum_map[i].uri,  row->col[1], sizeof(id->enum_map[i].uri));
		id->enum_count++;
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

/* <stir><spam> had no enabled attribute -- its presence was the switch. There
 * is no sub-section presence row, so the equivalent is "an action was
 * provisioned"; spam.action is the one field with no useful default. */
static void load_stir(const mm_cfg_rows_t *r, mm_stir_cfg_t *s,
                      switch_memory_pool_t *pool)
{
	const char *spam_action = mm_cfg_str(r, "stir", "spam.action", NULL);
	uint32_t i;

	memset(s, 0, sizeof(*s));
	s->configured = mm_cfg_section_on(r, "stir");
	switch_copy_string(s->mode, mm_cfg_str(r, "stir", "mode", "local"), sizeof(s->mode));
	s->cert_cache_ttl = mm_cfg_int(r, "stir", "cert-cache-ttl", 3600);
	if (!s->configured) return;

	/* STI-AS */
	s->as_enabled = mm_cfg_bool(r, "stir", "as.enabled", 0);
	switch_copy_string(s->as_attest, mm_cfg_str(r, "stir", "as.attest", "A"),
	                   sizeof(s->as_attest));
	switch_copy_string(s->as_x5u, mm_cfg_str(r, "stir", "as.x5u", ""),
	                   sizeof(s->as_x5u));
	if (s->as_enabled) {
		const char *key = mm_cfg_str(r, "stir", "as.signing-key", "");
		s->as_key = load_ec_key(key);
		if (!s->as_key)
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
				"MM_STIR as signing-key not loadable (%s) — signing disabled\n", key);
	}

	/* STI-VS */
	s->vs_enabled = mm_cfg_bool(r, "stir", "vs.enabled", 0);
	s->vs_iat_freshness = mm_cfg_int(r, "stir", "vs.iat-freshness", 60);
	load_trust_dir(s, mm_cfg_str(r, "stir", "vs.trust-store", ""), pool);
	for (i = 0; i < r->list_count[MM_CFG_LIST_STIR_CERT] &&
	            s->vs_cert_count < MM_STIR_CERT_MAX; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_STIR_CERT][i];
		X509 *cert = load_cert_file(row->col[1]);
		if (cert) {
			switch_copy_string(s->vs_certs[s->vs_cert_count].x5u, row->col[0],
			                   sizeof(s->vs_certs[s->vs_cert_count].x5u));
			s->vs_certs[s->vs_cert_count].cert = cert;
			s->vs_cert_count++;
		}
	}
	if (s->vs_enabled && !s->vs_store)
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"MM_STIR vs enabled with no trust-store: incoming certs trusted from operator-pinned "
			"<cert> only (no chain validation), Redis cert cache disabled\n");

	/* spam analytics */
	if (spam_action) {
		s->spam_configured = 1;
		s->spam_threshold = mm_cfg_int(r, "stir", "spam.threshold", 0);
		switch_copy_string(s->spam_action, spam_action, sizeof(s->spam_action));
		switch_copy_string(s->spam_target,
		                   mm_cfg_str(r, "stir", "spam.target", ""),
		                   sizeof(s->spam_target));
		switch_copy_string(s->spam_announce_id,
		                   mm_cfg_str(r, "stir", "spam.announce-id", ""),
		                   sizeof(s->spam_announce_id));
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

/* Covers both <emergency> and <priority>: they share mm_emerg_cfg_t because
 * MPS priority is evaluated on the same path as emergency treatment. */
static switch_status_t load_emergency(const mm_cfg_rows_t *r, mm_emerg_cfg_t *e,
                                      char *errbuf, size_t errlen)
{
	uint32_t i;
	memset(e, 0, sizeof(*e));

	e->configured = mm_cfg_section_on(r, "emergency");
	switch_copy_string(e->urn_prefix,
	                   mm_cfg_str(r, "emergency", "service-urn-prefix", "urn:service:sos"),
	                   sizeof(e->urn_prefix));
	switch_copy_string(e->marker_var,
	                   mm_cfg_str(r, "emergency", "upstream-marker-var", ""),
	                   sizeof(e->marker_var));
	e->charge = mm_cfg_bool(r, "emergency", "charge", 0);

	if (mm_cfg_list_cap(r, MM_CFG_LIST_EMERG_NUMBER, MM_EMERG_NUM_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	for (i = 0; i < r->list_count[MM_CFG_LIST_EMERG_NUMBER]; i++) {
		switch_copy_string(e->numbers[i],
		                   r->lists[MM_CFG_LIST_EMERG_NUMBER][i].col[0],
		                   sizeof(e->numbers[i]));
		e->number_count++;
	}

	e->mps_configured = mm_cfg_section_on(r, "priority");
	e->mps_bypass_barring       = mm_cfg_bool(r, "priority", "bypass-barring", 1);
	e->mps_bypass_charging_deny = mm_cfg_bool(r, "priority", "bypass-charging-deny", 0);

	if (mm_cfg_list_cap(r, MM_CFG_LIST_PRIORITY_NS, MM_MPS_NS_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	for (i = 0; i < r->list_count[MM_CFG_LIST_PRIORITY_NS]; i++) {
		switch_copy_string(e->mps_ns[i],
		                   r->lists[MM_CFG_LIST_PRIORITY_NS][i].col[0],
		                   sizeof(e->mps_ns[i]));
		e->mps_ns_count++;
	}
	return SWITCH_STATUS_SUCCESS;
}

static switch_status_t load_roaming(const mm_cfg_rows_t *r, mm_roam_cfg_t *rc,
                                    char *errbuf, size_t errlen)
{
	uint32_t i;
	memset(rc, 0, sizeof(*rc));

	rc->configured = mm_cfg_section_on(r, "roaming");
	switch_copy_string(rc->mode, mm_cfg_str(r, "roaming", "mode", "local"),
	                   sizeof(rc->mode));
	switch_copy_string(rc->home_network_id,
	                   mm_cfg_str(r, "roaming", "home-network-id", ""),
	                   sizeof(rc->home_network_id));
	switch_copy_string(rc->default_policy,
	                   mm_cfg_str(r, "roaming", "default-policy", "home"),
	                   sizeof(rc->default_policy));

	if (mm_cfg_list_cap(r, MM_CFG_LIST_ROAMING_VISITED, MM_ROAM_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	/* Rows arrive ORDER BY seq. mm_roam.c walks this array and takes the first
	 * match, so the array order is the policy. */
	for (i = 0; i < r->list_count[MM_CFG_LIST_ROAMING_VISITED]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_ROAMING_VISITED][i];
		switch_copy_string(rc->entries[i].match,  row->col[0], sizeof(rc->entries[i].match));
		switch_copy_string(rc->entries[i].policy, row->col[1], sizeof(rc->entries[i].policy));
		switch_copy_string(rc->entries[i].route,  row->col[2], sizeof(rc->entries[i].route));
		rc->entries[i].anchor = atoi(row->col[3]);
		rc->entry_count++;
	}
	return SWITCH_STATUS_SUCCESS;
}

static switch_status_t load_lawful(const mm_cfg_rows_t *r, mm_li_cfg_t *l,
                                   char *errbuf, size_t errlen)
{
	uint32_t i;
	memset(l, 0, sizeof(*l));

	l->configured = mm_cfg_section_on(r, "lawful-intercept");
	switch_copy_string(l->mode, mm_cfg_str(r, "lawful-intercept", "mode", "local"),
	                   sizeof(l->mode));
	switch_copy_string(l->iri_sink, mm_cfg_str(r, "lawful-intercept", "iri-sink", ""),
	                   sizeof(l->iri_sink));
	switch_copy_string(l->cc_sink, mm_cfg_str(r, "lawful-intercept", "cc-sink", ""),
	                   sizeof(l->cc_sink));

	/* A dropped LI endpoint is the kind of thing found during an audit, not
	 * during operation. The XML path truncated here without a word. */
	if (mm_cfg_list_cap(r, MM_CFG_LIST_LI_ENDPOINT, MM_LI_EP_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	for (i = 0; i < r->list_count[MM_CFG_LIST_LI_ENDPOINT]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_LI_ENDPOINT][i];
		switch_copy_string(l->endpoints[i].name, row->col[0], sizeof(l->endpoints[i].name));
		switch_copy_string(l->endpoints[i].x2,   row->col[1], sizeof(l->endpoints[i].x2));
		switch_copy_string(l->endpoints[i].x3,   row->col[2], sizeof(l->endpoints[i].x3));
		l->endpoint_count++;
	}
	return SWITCH_STATUS_SUCCESS;
}

static void load_imssf(const mm_cfg_rows_t *r, mm_imssf_cfg_t *m)
{
	uint32_t i;
	memset(m, 0, sizeof(*m));

	m->configured = mm_cfg_section_on(r, "im-ssf");
	m->enabled    = mm_cfg_bool(r, "im-ssf", "enabled", 0);
	m->require_subscription = mm_cfg_bool(r, "im-ssf", "require-subscription", 0);

	/* No cap check: cfg_imssf_trigger's primary key bounds it at four rows. */
	for (i = 0; i < r->list_count[MM_CFG_LIST_IMSSF_TRIGGER]; i++) {
		const char *dp = r->lists[MM_CFG_LIST_IMSSF_TRIGGER][i].col[0];
		if      (!strcasecmp(dp, "setup"))      m->arm[0] = 1;
		else if (!strcasecmp(dp, "answer"))     m->arm[1] = 1;
		else if (!strcasecmp(dp, "disconnect")) m->arm[2] = 1;
		else if (!strcasecmp(dp, "ss"))         m->arm[3] = 1;
	}
}

static void load_ics(const mm_cfg_rows_t *r, mm_ics_cfg_t *i)
{
	memset(i, 0, sizeof(*i));
	i->configured = mm_cfg_section_on(r, "ics");
	switch_copy_string(i->msc_server_trunk,
	                   mm_cfg_str(r, "ics", "msc-server-trunk", ""),
	                   sizeof(i->msc_server_trunk));
}

/* Splits the colon-joined numeric tuple packed by the cfg_hook SELECT.
 * Returns the field at index i, or dflt. */
static int hook_tuple_int(const char *tuple, int idx, int dflt)
{
	const char *p = tuple;
	int i;
	for (i = 0; i < idx && p; i++) {
		p = strchr(p, ':');
		if (p) p++;
	}
	if (!p || !*p) return dflt;
	return atoi(p);
}

static void hook_tuple_str(const char *tuple, int idx, char *out, size_t olen)
{
	const char *p = tuple, *e;
	int i;
	*out = '\0';
	for (i = 0; i < idx && p; i++) {
		p = strchr(p, ':');
		if (p) p++;
	}
	if (!p) return;
	e = strchr(p, ':');
	if (e) { size_t n = (size_t)(e - p); if (n >= olen) n = olen - 1;
	         memcpy(out, p, n); out[n] = '\0'; }
	else switch_copy_string(out, p, olen);
}

static switch_status_t load_hook(mm_cfg_gen_t *g, const mm_cfg_rows_t *r,
                                 char *errbuf, size_t errlen)
{
	uint32_t i;
	mm_hook_cfg_t *h = &g->hook;

	memset(h, 0, sizeof(*h));
	if (!mm_cfg_section_on(r, "hook")) return SWITCH_STATUS_SUCCESS;
	h->configured     = 1;
	h->pool_size      = mm_cfg_int(r, "hook", "pool-size", 16);
	h->worker_threads = mm_cfg_int(r, "hook", "worker-threads", 4);
	h->queue_depth    = mm_cfg_int(r, "hook", "queue-depth", 1024);
	switch_copy_string(h->media_sink_dir, mm_cfg_str(r, "hook", "media-sink-dir", ""),
	                   sizeof(h->media_sink_dir));

	if (mm_cfg_list_cap(r, MM_CFG_LIST_HOOK, MM_HOOK_POINT_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;

	for (i = 0; i < r->list_count[MM_CFG_LIST_HOOK]; i++) {
		const mm_cfg_row_list_t *row = &r->lists[MM_CFG_LIST_HOOK][i];
		mm_hook_point_t pt = mm_hook_point_from_str(row->col[0]);
		mm_hook_point_cfg_t *e;
		char pol[16];

		if (pt == MM_HOOK_POINT_MAX) {
			switch_snprintf(errbuf, errlen, "cfg_hook: unknown point '%s'", row->col[0]);
			return SWITCH_STATUS_FALSE;
		}
		e = &h->entries[pt];
		switch_copy_string(e->driver, row->col[1], sizeof(e->driver));
		switch_copy_string(e->url,    row->col[2], sizeof(e->url));

		e->enabled = hook_tuple_int(row->col[3], 1, 0);

		/* row->col[3] packs vendor:enabled:...:header_allowlist into one
		 * 256-byte SQL column (MM_CFG_LIST_COLS shape, shared by every list
		 * table). If the packed string is this close to that cap,
		 * header_allowlist -- packed last -- has very likely already been
		 * truncated by the SQL fetch, before we ever get here. Fail the
		 * generation instead of silently loading a clipped allowlist (same
		 * "reject, don't degrade" policy as mm_cfg_list_cap()). Only checked
		 * for enabled rows, matching the scoping of the checks below. */
		if (e->enabled && strlen(row->col[3]) >= sizeof(row->col[3]) - 6) {
			switch_snprintf(errbuf, errlen,
				"cfg_hook %s: packed config too long (near the %zu-byte column limit) "
				"-- shorten header_allowlist", mm_hook_point_name(pt), sizeof(row->col[3]) - 1);
			return SWITCH_STATUS_FALSE;
		}

		hook_tuple_str(row->col[3], 0, e->vendor, sizeof(e->vendor));
		e->timeout_ms            = hook_tuple_int(row->col[3], 2, 50);
		e->connect_timeout_ms    = hook_tuple_int(row->col[3], 3, 20);
		hook_tuple_str(row->col[3], 4, pol, sizeof(pol));
		e->fail_open             = strcasecmp(pol, "closed") != 0;
		e->fail_code             = hook_tuple_int(row->col[3], 5, 500);
		e->breaker_threshold     = hook_tuple_int(row->col[3], 6, 5);
		e->breaker_cooldown_secs = hook_tuple_int(row->col[3], 7, 30);
		e->max_response_bytes    = hook_tuple_int(row->col[3], 8, 65536);
		hook_tuple_str(row->col[3], 9, e->header_allowlist, sizeof(e->header_allowlist));

		if (!e->enabled) continue;

		/* apply_fail_policy()'s FAIL_CLOSED branch hangs up the channel --
		 * correct for the three synchronous points (the pipeline is mid-setup),
		 * meaningless or actively harmful for the two event-bound points, where
		 * the call may already be ringing or fully connected by the time the
		 * async worker runs. Reject at load rather than let a misconfiguration
		 * tear down live calls the first time the handler has a bad day. */
		if (!e->fail_open && (pt == MM_HOOK_ON_RESPONSE || pt == MM_HOOK_POST_DIAL)) {
			switch_snprintf(errbuf, errlen,
				"cfg_hook %s: fail_policy=closed is not supported at this hook point "
				"(event-bound points cannot gate a call already in progress) -- use fail_policy=open",
				mm_hook_point_name(pt));
			return SWITCH_STATUS_FALSE;
		}

		/* Global constraint: a total cap below the connect cap means any call
		 * needing a fresh connection can never succeed. Fail the generation
		 * rather than ship a config that works only while the pool is warm. */
		if (e->timeout_ms < e->connect_timeout_ms) {
			switch_snprintf(errbuf, errlen,
				"cfg_hook %s: timeout_ms (%d) < connect_timeout_ms (%d)",
				mm_hook_point_name(pt), e->timeout_ms, e->connect_timeout_ms);
			return SWITCH_STATUS_FALSE;
		}
		if (zstr(e->url)) {
			switch_snprintf(errbuf, errlen, "cfg_hook %s: enabled with empty url",
				mm_hook_point_name(pt));
			return SWITCH_STATUS_FALSE;
		}
	}
	return SWITCH_STATUS_SUCCESS;
}

/* Parse the bootstrap stub: the DSNs and propagation knobs. Redis params are
 * read separately and earlier, in mod_mmtel.c, because the Redis client must
 * be up before this function can reach its own last-good fallback. */
static switch_status_t parse_bootstrap(switch_xml_t cfg, mm_cfg_gen_t *gen,
                                       char *errbuf, size_t errlen)
{
	switch_xml_t cx  = switch_xml_child(cfg, "config");
	switch_xml_t cdb = cx ? switch_xml_child(cx, "db") : NULL;
	switch_xml_t na  = switch_xml_child(cfg, "number-analysis");
	switch_xml_t ndb = na ? switch_xml_child(na, "db") : NULL;
	const char *dsn, *poll, *deb, *chan;

	if (!cdb || zstr(switch_xml_attr(cdb, "dsn"))) {
		switch_snprintf(errbuf, errlen,
		                "<config> needs a <db dsn=\"...\"/> element");
		return SWITCH_STATUS_FALSE;
	}
	switch_copy_string(gen->cfg_dsn, switch_xml_attr(cdb, "dsn"), sizeof(gen->cfg_dsn));

	poll = switch_xml_attr(cdb, "poll-interval");
	deb  = switch_xml_attr(cdb, "debounce-ms");
	chan = switch_xml_attr(cdb, "channel");
	/* A 30s safety-net poll and a 1s debounce. poll-interval="0" turns polling
	 * off, which is only ever right in a test rig -- it removes the mechanism
	 * that bounds staleness when a publish is lost. */
	gen->cfg_poll_secs   = zstr(poll) ? 30   : atoi(poll);
	gen->cfg_debounce_ms = zstr(deb)  ? 1000 : atoi(deb);
	if (gen->cfg_poll_secs   < 0) gen->cfg_poll_secs   = 30;
	if (gen->cfg_debounce_ms < 0) gen->cfg_debounce_ms = 1000;
	switch_copy_string(gen->cfg_channel, zstr(chan) ? "mmtel:invalidate" : chan,
	                   sizeof(gen->cfg_channel));

	/* number-analysis keeps its own DSN: it is a database connection, and
	 * pointing it at the same database as <config> or a different one is a
	 * deployment choice with no code consequence. */
	dsn = ndb ? switch_xml_attr(ndb, "dsn") : NULL;
	if (na && zstr(dsn)) {
		switch_snprintf(errbuf, errlen,
		                "<number-analysis> needs a <db dsn=\"...\"/> element");
		return SWITCH_STATUS_FALSE;
	}
	if (!zstr(dsn)) switch_copy_string(gen->na_dsn, dsn, sizeof(gen->na_dsn));

	poll = ndb ? switch_xml_attr(ndb, "poll-interval") : NULL;
	deb  = ndb ? switch_xml_attr(ndb, "debounce-ms")   : NULL;
	chan = ndb ? switch_xml_attr(ndb, "channel")       : NULL;
	gen->na_poll_secs   = zstr(poll) ? 30   : atoi(poll);
	gen->na_debounce_ms = zstr(deb)  ? 1000 : atoi(deb);
	if (gen->na_poll_secs   < 0) gen->na_poll_secs   = 30;
	if (gen->na_debounce_ms < 0) gen->na_debounce_ms = 1000;
	switch_copy_string(gen->na_channel, zstr(chan) ? "mmtel:na:invalidate" : chan,
	                   sizeof(gen->na_channel));
	return SWITCH_STATUS_SUCCESS;
}

/* Interpret one row snapshot into a generation. Split from the swap so the
 * database path and the Redis last-good path share it exactly. */
static switch_status_t build_from_rows(const mm_cfg_rows_t *rows, mm_cfg_gen_t *gen,
                                       char *errbuf, size_t errlen)
{
	if (load_settings(rows, &gen->st, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	if (zstr(gen->st.scscf_gateway)) {
		switch_snprintf(errbuf, errlen, "missing required param scscf-gateway");
		return SWITCH_STATUS_FALSE;
	}
	if (load_identity(rows, &gen->identity, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	if (load_emergency(rows, &gen->emerg, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	if (load_roaming(rows, &gen->roam, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	if (load_lawful(rows, &gen->li, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	if (mm_cfg_list_cap(rows, MM_CFG_LIST_STIR_CERT, MM_STIR_CERT_MAX, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	load_stir(rows, &gen->stir, gen->pool);
	load_imssf(rows, &gen->imssf);
	load_ics(rows, &gen->ics);
	if (load_hook(gen, rows, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return SWITCH_STATUS_FALSE;
	gen->cfg_revision = rows->revision;
	return SWITCH_STATUS_SUCCESS;
}

/* Reading needs two passes -- count records to size the arrays, then fill
 * them -- so the sink runs twice over the same buffer. */
typedef struct {
	mm_cfg_rows_t *rows;
	switch_memory_pool_t *pool;
	int counting;
	uint32_t pidx, sidx;
	uint32_t lidx[MM_CFG_LIST_MAX];
} blob_ctx_t;

static void blob_sink(char kind, int nf, char f[][256], void *user)
{
	blob_ctx_t *c = user;
	mm_cfg_rows_t *r = c->rows;

	switch (kind) {
	case 'R':
		if (!c->counting) r->revision = strtoll(f[0], NULL, 10);
		break;
	case 'S':
		if (c->counting) { r->section_count++; break; }
		if (c->sidx >= r->section_count) break;
		switch_copy_string(r->sections[c->sidx].section, f[0],
		                   sizeof(r->sections[c->sidx].section));
		r->sections[c->sidx].enabled = atoi(f[1]);
		c->sidx++;
		break;
	case 'P':
		if (c->counting) { r->param_count++; break; }
		if (c->pidx >= r->param_count) break;
		switch_copy_string(r->params[c->pidx].section, f[0],
		                   sizeof(r->params[c->pidx].section));
		switch_copy_string(r->params[c->pidx].name, f[1],
		                   sizeof(r->params[c->pidx].name));
		switch_copy_string(r->params[c->pidx].value, f[2],
		                   sizeof(r->params[c->pidx].value));
		c->pidx++;
		break;
	case 'L': {
		int id = atoi(f[0]);
		int col;
		if (id < 0 || id >= MM_CFG_LIST_MAX) break;
		if (c->counting) { r->list_count[id]++; break; }
		if (c->lidx[id] >= r->list_count[id]) break;
		r->lists[id][c->lidx[id]].seq = atoi(f[1]);
		for (col = 0; col < MM_CFG_LIST_COLS && col + 2 < nf; col++)
			switch_copy_string(r->lists[id][c->lidx[id]].col[col], f[col + 2],
			                   sizeof(r->lists[id][c->lidx[id]].col[col]));
		c->lidx[id]++;
		break;
	}
	default: break;
	}
}

static switch_status_t mm_cfg_blob_load(switch_memory_pool_t *pool, mm_cfg_rows_t *rows,
                                        char *errbuf, size_t errlen)
{
	char key[128];
	char *val = NULL;
	blob_ctx_t ctx;
	int i;

	memset(rows, 0, sizeof(*rows));
	switch_snprintf(key, sizeof(key), "%s:config:rows", mm_redis_prefix());
	if (mm_redis_get(key, &val) != SWITCH_STATUS_SUCCESS || !val) {
		switch_safe_free(val);
		switch_snprintf(errbuf, errlen, "no redis config cache");
		return SWITCH_STATUS_FALSE;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.rows = rows;
	ctx.pool = pool;
	ctx.counting = 1;
	if (mm_cfg_blob_read(val, blob_sink, &ctx) != 0) {
		switch_safe_free(val);
		switch_snprintf(errbuf, errlen, "redis config cache is malformed");
		return SWITCH_STATUS_FALSE;
	}

	if (rows->param_count)
		rows->params = switch_core_alloc(pool, sizeof(*rows->params) * rows->param_count);
	if (rows->section_count)
		rows->sections = switch_core_alloc(pool, sizeof(*rows->sections) * rows->section_count);
	for (i = 0; i < MM_CFG_LIST_MAX; i++)
		if (rows->list_count[i])
			rows->lists[i] = switch_core_alloc(pool,
			                                   sizeof(mm_cfg_row_list_t) * rows->list_count[i]);

	ctx.counting = 0;
	ctx.pidx = ctx.sidx = 0;
	memset(ctx.lidx, 0, sizeof(ctx.lidx));
	mm_cfg_blob_read(val, blob_sink, &ctx);
	switch_safe_free(val);
	return SWITCH_STATUS_SUCCESS;
}

/* 256 KiB ceiling. A configuration that does not fit is a configuration
 * nobody should be running; failing to cache it costs the boot fallback, not
 * the running node. */
#define MM_CFG_BLOB_MAX (256 * 1024)

static void mm_cfg_blob_store(const mm_cfg_rows_t *rows)
{
	char *buf = malloc(MM_CFG_BLOB_MAX);
	size_t used = 0;
	uint32_t i;
	int n, ok = 1, li;
	char key[128];

	if (!buf) return;
	buf[0] = '\0';

#define PUT(expr) do { \
		n = (expr); \
		if (n < 0) { ok = 0; goto done; } \
		used += (size_t)n; \
	} while (0)

	PUT(mm_cfg_blob_put_revision(buf + used, MM_CFG_BLOB_MAX - used,
	                             (long long)rows->revision));
	for (i = 0; i < rows->section_count; i++)
		PUT(mm_cfg_blob_put_section(buf + used, MM_CFG_BLOB_MAX - used,
		                            rows->sections[i].section,
		                            rows->sections[i].enabled));
	for (i = 0; i < rows->param_count; i++)
		PUT(mm_cfg_blob_put_param(buf + used, MM_CFG_BLOB_MAX - used,
		                          rows->params[i].section, rows->params[i].name,
		                          rows->params[i].value));
	for (li = 0; li < MM_CFG_LIST_MAX; li++) {
		for (i = 0; i < rows->list_count[li]; i++) {
			const mm_cfg_row_list_t *row = &rows->lists[li][i];
			const char *cols[MM_CFG_LIST_COLS];
			int c;
			for (c = 0; c < MM_CFG_LIST_COLS; c++) cols[c] = row->col[c];
			PUT(mm_cfg_blob_put_list(buf + used, MM_CFG_BLOB_MAX - used,
			                         li, row->seq, cols, MM_CFG_LIST_COLS));
		}
	}
#undef PUT

done:
	if (ok) {
		switch_snprintf(key, sizeof(key), "%s:config:rows", mm_redis_prefix());
		mm_redis_del(key);
		mm_redis_setex(key, 0, buf);
	} else {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		                  "mmtel: config too large to cache in redis; the boot "
		                  "fallback will be stale\n");
	}
	free(buf);
}

switch_status_t mm_config_load_and_swap(int startup, char *errbuf, size_t errlen)
{
	switch_xml_t xml = NULL, cfg = NULL;
	const char *source = "db";
	switch_memory_pool_t *pool = NULL;
	mm_cfg_gen_t *gen = NULL, *old;
	mm_cfg_rows_t rows;
	char dberr[256] = "";

	errbuf[0] = '\0';

	/* The bootstrap stub is the only thing still read from mmtel.conf, and it
	 * cannot come from Redis: without a DSN there is nothing to fall back to. */
	if (!(xml = switch_xml_open_cfg("mmtel.conf", &cfg, NULL))) {
		switch_snprintf(errbuf, errlen, "cannot open mmtel.conf");
		return SWITCH_STATUS_FALSE;
	}

	switch_core_new_memory_pool(&pool);
	gen = switch_core_alloc(pool, sizeof(*gen));
	gen->pool = pool;
	gen->refs = 1;                    /* the "current" reference */

	if (parse_bootstrap(cfg, gen, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		goto fail;

	if (mm_cfg_db_load(gen->cfg_dsn, pool, &rows, dberr, sizeof(dberr))
	    != SWITCH_STATUS_SUCCESS) {
		/* The database is the durable store, so losing it at boot is the
		 * failure the Redis copy exists for. On a reload the running
		 * generation is still serving, so there is nothing to rescue. */
		if (!startup) {
			switch_snprintf(errbuf, errlen, "%s", dberr);
			goto fail;
		}
		if (mm_cfg_blob_load(pool, &rows, errbuf, errlen) != SWITCH_STATUS_SUCCESS) {
			switch_snprintf(errbuf, errlen, "%s and no redis cache", dberr);
			goto fail;
		}
		source = "redis";
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		                  "mmtel: config database unavailable (%s), loaded last "
		                  "good config from the redis cache\n", dberr);
	}
	switch_set_string(gen->source, source);

	if (build_from_rows(&rows, gen, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		goto fail;
	if (build_analysis(cfg, gen, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		goto fail;

	/* atomic cutover: single pointer store under the mutex */
	switch_mutex_lock(C.mutex);
	old = C.cur;
	C.cur = gen;
	switch_mutex_unlock(C.mutex);
	if (old) mm_config_release(old);

	/* Only after the new generation is live: refresh the last-good copy. A
	 * generation that never went live is not one worth restoring at boot. */
	if (!strcmp(source, "db")) mm_cfg_blob_store(&rows);

	switch_xml_free(xml);
	return SWITCH_STATUS_SUCCESS;

fail:
	if (gen && gen->analysis) mm_analysis_destroy(gen->analysis);
	if (gen) mm_stir_cfg_free(&gen->stir);
	switch_core_destroy_memory_pool(&pool);
	switch_xml_free(xml);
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
