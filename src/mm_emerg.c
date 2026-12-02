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

#include "mm_emerg.h"

static volatile uint32_t g_emerg_hits = 0;
static volatile uint32_t g_mps_hits   = 0;
void mm_emerg_counts(uint32_t *emergency, uint32_t *mps)
{
	if (emergency) *emergency = g_emerg_hits;
	if (mps)       *mps       = g_mps_hits;
}

/* strip to bare digits for emergency-number comparison */
static void emerg_digits(const char *s, char *out, size_t outlen)
{
	size_t o = 0;
	if (!s) { if (outlen) out[0] = '\0'; return; }
	for (; *s && o + 1 < outlen; s++)
		if (*s >= '0' && *s <= '9') out[o++] = *s;
	out[o] = '\0';
}

mm_emerg_class_t mm_emerg_classify_raw(mm_cfg_gen_t *gen, const char *req_uri,
                                       const char *dialled, const char *rp,
                                       const char *marker, mm_emerg_result_t *out)
{
	mm_emerg_cfg_t *e = &gen->emerg;
	memset(out, 0, sizeof(*out));
	out->cls = MM_EMERG_NONE;

	/* 1. emergency (any signal) */
	if (e->configured) {
		const char *urn;
		/* a. service URN in the request-uri */
		if (!zstr(req_uri) && !zstr(e->urn_prefix) && (urn = switch_stristr(e->urn_prefix, req_uri))) {
			out->cls = MM_EMERG_EMERGENCY;
			out->priority = MM_EMERG_PRIO_MAX;
			/* capture "sos" plus any ".subtype" run of [A-Za-z.] */
			{
				char sub[16]; size_t o = 0; size_t plen = strlen(e->urn_prefix);
				/* ponytail: guard unsigned wrap — short prefix (<3) can't back up 3 chars */
				if (plen >= 3) {
					const char *base = urn + (plen - 3);
					for (; base && *base && o + 1 < sizeof(sub) &&
					       ((*base >= 'a' && *base <= 'z') || (*base >= 'A' && *base <= 'Z') || *base == '.'); base++)
						sub[o++] = *base;
				}
				sub[o] = '\0';
				switch_set_string(out->subtype, o ? sub : "sos");
			}
			return out->cls;
		}
		/* b. dialled emergency number */
		if (!zstr(dialled) && e->number_count) {
			char d[24]; int i;
			emerg_digits(dialled, d, sizeof(d));
			for (i = 0; i < e->number_count; i++) {
				char cfg[24];
				emerg_digits(e->numbers[i], cfg, sizeof(cfg));
				if (!zstr(cfg) && !strcmp(cfg, d)) {
					out->cls = MM_EMERG_EMERGENCY; out->priority = MM_EMERG_PRIO_MAX;
					switch_set_string(out->subtype, "sos");
					return out->cls;
				}
			}
		}
		/* c. upstream E-CSCF marker */
		if (!zstr(e->marker_var) && !zstr(marker)) {
			out->cls = MM_EMERG_EMERGENCY; out->priority = MM_EMERG_PRIO_MAX;
			switch_set_string(out->subtype, "sos");
			return out->cls;
		}
	}

	/* 2. MPS: whitelisted Resource-Priority namespace */
	if (e->mps_configured && !zstr(rp) && e->mps_ns_count) {
		/* RFC 4412 may carry "ns1.p1, ns2.p2"; first whitelisted namespace wins */
		char buf[128]; char *tok, *save = NULL;
		switch_copy_string(buf, rp, sizeof(buf));
		for (tok = strtok_r(buf, ", ", &save); tok; tok = strtok_r(NULL, ", ", &save)) {
			char *dot = strchr(tok, '.');
			char nsname[16]; int i;
			if (!dot) continue;
			*dot = '\0';
			switch_copy_string(nsname, tok, sizeof(nsname));
			for (i = 0; i < e->mps_ns_count; i++) {
				if (!strcasecmp(nsname, e->mps_ns[i])) {
					out->cls = MM_EMERG_MPS;
					out->priority = atoi(dot + 1);
					switch_set_string(out->ns, nsname);
					return out->cls;
				}
			}
		}
	}

	return out->cls;
}

switch_status_t mm_emerg_classify(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                  const char *callee_raw, mm_emerg_result_t *out)
{
	switch_channel_t *channel = switch_core_session_get_channel(session);
	const char *req_uri = switch_channel_get_variable(channel, "mmtel_req_uri");
	const char *rp = switch_channel_get_variable(channel, "sip_Resource-Priority");
	const char *marker = NULL;
	if (zstr(req_uri)) req_uri = switch_channel_get_variable(channel, "sip_req_uri");
	if (zstr(req_uri)) req_uri = callee_raw;
	if (zstr(rp)) rp = switch_channel_get_variable(channel, "sip_h_Resource-Priority");
	if (!zstr(gen->emerg.marker_var))
		marker = switch_channel_get_variable(channel, gen->emerg.marker_var);

	mm_emerg_classify_raw(gen, req_uri, callee_raw, rp, marker, out);

	if (out->cls == MM_EMERG_EMERGENCY) {
		g_emerg_hits++;
		switch_channel_set_variable(channel, "mmtel_emergency", out->subtype);
		switch_channel_set_variable(channel, "mmtel_priority", "100");
		if (!gen->emerg.charge) switch_channel_set_variable(channel, "mmtel_no_charge", "1");
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			"MM_EMERG subtype=%s charge=%s\n", out->subtype, gen->emerg.charge ? "on" : "off");
	} else if (out->cls == MM_EMERG_MPS) {
		g_mps_hits++;
		char v[24];
		switch_snprintf(v, sizeof(v), "%s.%d", out->ns, out->priority);
		switch_channel_set_variable(channel, "mmtel_mps", v);
		switch_channel_set_variable(channel, "mmtel_priority", v + strlen(out->ns) + 1);
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_NOTICE,
			"MM_MPS ns=%s priority=%d bypass_barring=%d\n",
			out->ns, out->priority, gen->emerg.mps_bypass_barring);
	}
	return SWITCH_STATUS_SUCCESS;
}
