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

#include "mm_ccbs.h"
#include "mm_redis.h"
#include "mm_reg.h"
#include "mm_charging.h"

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

static switch_memory_pool_t *ccbs_pool;

void mm_ccbs_init(switch_memory_pool_t *pool)
{
	ccbs_pool = pool;
}

struct ccbs_recall_ctx {
	char caller_impu[256];
	char target[256];
};

static void *SWITCH_THREAD_FUNC ccbs_recall_run(switch_thread_t *thread, void *obj)
{
	struct ccbs_recall_ctx *ctx = (struct ccbs_recall_ctx *)obj;
	mm_cfg_gen_t *gen = mm_config_acquire();
	mm_reg_contact_t ct[MM_REG_MAX_CONTACTS];
	int nct;

	(void)thread;
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	                  "MM_CCBS recall caller=%s target=%s\n", ctx->caller_impu, ctx->target);

	if (!gen) { free(ctx); return NULL; }

	nct = mm_reg_lookup(ctx->caller_impu, ct, MM_REG_MAX_CONTACTS);
	if (nct > 0) {
		switch_core_session_t *a_leg = NULL, *b_leg = NULL;
		switch_call_cause_t cause = SWITCH_CAUSE_NONE;
		char a_dialstr[512];
		char a_user[256];
		char pcv[192];
		const char *ruri = !zstr(ct[0].gruu) ? ct[0].gruu : ct[0].contact;
		const char *at;

		/* Registered contacts are stored as full "sip:user@host" URIs (mm_reg_on_register).
		 * The gateway dial-string wants a bare addr-spec: passed through whole, mod_sofia
		 * treats the embedded "@host" as a real destination and tries to resolve it instead
		 * of routing via the gateway's configured proxy, hanging the origination. Strip
		 * scheme and host the same way mm_ccbs.c's own b-leg dial string does below. */
		if (!strncasecmp(ruri, "sips:", 5)) ruri += 5;
		else if (!strncasecmp(ruri, "sip:", 4)) ruri += 4;
		else if (!strncasecmp(ruri, "tel:", 4)) ruri += 4;
		switch_copy_string(a_user, ruri, sizeof(a_user));
		if ((at = strchr(a_user, '@'))) a_user[at - a_user] = '\0';

		/* CCBS recall: mmtel originates both legs itself (no CSCF in between for either hop),
		 * so it owns orig-ioi on each -- distinct icid per leg, they're separate dialogs. */
		mm_pcv_orig_value(gen, pcv, sizeof(pcv));
		switch_snprintf(a_dialstr, sizeof(a_dialstr),
		                "{origination_caller_id_number=recall,sip_h_P-Charging-Vector='%s'}sofia/gateway/%s/%s",
		                pcv, gen->st.scscf_gateway, a_user);
		if (switch_ivr_originate(NULL, &a_leg, &cause, a_dialstr, (uint32_t)gen->st.no_reply_timer,
		                         NULL, NULL, NULL, NULL, NULL, SOF_NONE, NULL, NULL) == SWITCH_STATUS_SUCCESS && a_leg) {
			char b_dialstr[350];
			const char *addr = ctx->target;
			if (!strncasecmp(addr, "sips:", 5)) addr += 5;
			else if (!strncasecmp(addr, "sip:", 4)) addr += 4;
			else if (!strncasecmp(addr, "tel:", 4)) addr += 4;
			mm_pcv_orig_value(gen, pcv, sizeof(pcv));
			switch_snprintf(b_dialstr, sizeof(b_dialstr), "{sip_h_P-Charging-Vector='%s'}sofia/gateway/%s/%s",
			                pcv, gen->st.scscf_gateway, addr);
			if (switch_ivr_originate(NULL, &b_leg, &cause, b_dialstr, (uint32_t)gen->st.no_reply_timer,
			                         NULL, NULL, NULL, NULL, NULL, SOF_NONE, NULL, NULL) == SWITCH_STATUS_SUCCESS && b_leg) {
				switch_ivr_multi_threaded_bridge(a_leg, b_leg, NULL, NULL, NULL);
				switch_core_session_rwunlock(b_leg);
			} else {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
				                  "MM_CCBS recall_failed reason=target_unreachable\n");
				switch_channel_hangup(switch_core_session_get_channel(a_leg), SWITCH_CAUSE_NO_ROUTE_DESTINATION);
			}
			switch_core_session_rwunlock(a_leg);
		} else {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
			                  "MM_CCBS recall_failed reason=caller_no_answer\n");
		}
	} else {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		                  "MM_CCBS recall_failed reason=caller_unreachable\n");
	}

	mm_config_release(gen);
	free(ctx);
	return NULL;
}

static void spawn_recall(const char *caller_impu, const char *target)
{
	struct ccbs_recall_ctx *ctx = malloc(sizeof(*ctx));
	switch_thread_t *thread;
	switch_threadattr_t *attr = NULL;
	if (!ctx) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR, "MM_CCBS recall_failed reason=alloc_failed\n");
		return;
	}
	switch_copy_string(ctx->caller_impu, caller_impu, sizeof(ctx->caller_impu));
	switch_copy_string(ctx->target, target, sizeof(ctx->target));
	switch_threadattr_create(&attr, ccbs_pool);
	switch_threadattr_detach_set(attr, 1);
	switch_threadattr_stacksize_set(attr, SWITCH_THREAD_STACKSIZE);
	if (switch_thread_create(&thread, attr, ccbs_recall_run, ctx, ccbs_pool) != SWITCH_STATUS_SUCCESS) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING, "MM_CCBS recall thread-create failed\n");
		free(ctx);
	}
}

void mm_ccbs_on_register(const char *impu)
{
	char pat[384], keys[64][256];
	int n, i;
	if (zstr(impu) || !mm_redis_up()) return;
	switch_snprintf(pat, sizeof(pat), "%s:ccbs:%s:*", mm_redis_prefix(), impu);
	n = mm_redis_scan(pat, keys, 64);
	for (i = 0; i < n; i++) {
		char *blob = NULL;
		if (mm_redis_get(keys[i], &blob) != SWITCH_STATUS_SUCCESS || zstr(blob)) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			                  "MM_CCBS recall_failed reason=redis_get_failed key=%s\n", keys[i]);
			switch_safe_free(blob);
			continue;   /* transient: leave the record in place, don't delete it */
		}
		{
			char *dup = strdup(blob), *save = NULL;
			if (!dup) {
				switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR,
				                  "MM_CCBS recall_failed reason=alloc_failed key=%s\n", keys[i]);
				switch_safe_free(blob);
				continue;   /* transient: leave the record in place, don't delete it */
			}
			{
				char *caller = strtok_r(dup, "\t", &save);
				char *target = strtok_r(NULL, "\t", &save);
				if (caller && target) {
					spawn_recall(caller, target);
				} else {
					switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
					                  "MM_CCBS recall_failed reason=malformed_record key=%s\n", keys[i]);
				}
			}
			free(dup);
		}
		switch_safe_free(blob);
		mm_redis_del(keys[i]);   /* single-shot: only delete after a genuine attempt or confirmed-malformed record */
	}
}
