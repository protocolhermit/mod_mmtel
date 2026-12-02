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

#include "mm_sync.h"
#include "mm_config.h"
#include "mm_cfg_db.h"
#include "mm_analysis.h"
#include "mm_na_db.h"
#include "mm_na_scope.h"
#include "mm_redis.h"

/* Consecutive failed cycles before the log escalates from DEBUG to WARNING.
 * One failed poll is a blip; three in a row means this node is drifting and
 * somebody should know before it shows up as a misroute. */
#define MM_SYNC_FAIL_WARN 3

static struct {
	switch_mutex_t      *mutex;
	switch_thread_cond_t *cond;
	switch_thread_t     *thread;
	int                  running;
	int                  kicked;        /* a wake arrived; deadline is armed */
	switch_time_t        deadline;      /* usec; 0 = no debounce pending */

	/* statistics, read by mmtel status */
	time_t   last_attempt;
	time_t   last_ok;
	uint32_t cycles;
	uint32_t rebuilds;
	uint32_t failures;
	int      fail_run;
	char     last_err[256];
} S;

/* Returns 1 when a reload happened. Must not be called with a generation
 * reference held: mm_config_load_and_swap() replaces the current generation,
 * and the number-analysis phase that follows has to read na_dsn from the new
 * one, not the one it was holding. */
static int config_phase(char *errbuf, size_t errlen)
{
	mm_cfg_gen_t *gen = mm_config_acquire();
	char dsn[256];
	int64_t my_rev, db_rev = 0;

	if (!gen) return 0;
	switch_copy_string(dsn, gen->cfg_dsn, sizeof(dsn));
	my_rev = gen->cfg_revision;
	mm_config_release(gen);           /* released before the swap, deliberately */

	if (zstr(dsn)) return 0;
	if (mm_cfg_db_revision(dsn, &db_rev, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return -1;
	if (db_rev <= my_rev) return 0;   /* current */

	if (mm_config_load_and_swap(0, errbuf, errlen) != SWITCH_STATUS_SUCCESS)
		return -1;

	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
	                  "mmtel: configuration reloaded, revision %lld -> %lld\n",
	                  (long long)my_rev, (long long)db_rev);
	return 1;
}

/* One synchronisation cycle. Returns SWITCH_STATUS_SUCCESS when the node is
 * known to be current, which includes "nothing had changed". */
static switch_status_t sync_once(char *errbuf, size_t errlen)
{
	mm_cfg_gen_t *gen;
	int64_t db_rev = 0, my_rev = 0;
	switch_status_t st = SWITCH_STATUS_SUCCESS;
	int rebuilt = 0, cfg_rc;

	errbuf[0] = '\0';

	/* Configuration first: a reload can change na_dsn, so it must settle
	 * before the number-analysis phase reads it. */
	cfg_rc = config_phase(errbuf, errlen);
	if (cfg_rc > 0) rebuilt = 1;
	if (cfg_rc < 0) {
		/* A config failure must not mask the number-analysis phase: they are
		 * separate databases and either can be down on its own. Record the
		 * error and carry on; the cycle reports failure at the end. */
		st = SWITCH_STATUS_FALSE;
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG,
		                  "mmtel: config sync failed: %s\n", errbuf);
	}

	gen = mm_config_acquire();
	if (!gen || !gen->analysis || zstr(gen->na_dsn)) {
		/* Number-analysis is optional; a node with only module configuration
		 * in a database is a legitimate deployment. */
		if (gen) mm_config_release(gen);
		gen = NULL;             /* avoid a double release at done: below */
		goto done;
	}

	if (mm_na_db_revision(gen->na_dsn, &db_rev, errbuf, errlen)
	    != SWITCH_STATUS_SUCCESS) {
		st = SWITCH_STATUS_FALSE;
		goto done;
	}

	my_rev = mm_analysis_revision(gen->analysis);
	if (db_rev <= my_rev) goto done;   /* current */

	{
		mm_na_scope_set_t scope;
		if (mm_na_db_changes(gen->na_dsn, my_rev, &scope, errbuf, errlen)
		    != SWITCH_STATUS_SUCCESS) {
			st = SWITCH_STATUS_FALSE;
			goto done;
		}

		if (!mm_na_scope_is_full(&scope)) {
			const char *names[MM_NA_SCOPE_MAX];
			int i, n = mm_na_scope_count(&scope);
			for (i = 0; i < n; i++) names[i] = mm_na_scope_name(&scope, i);

			/* Claim only the revisions this rebuild actually applied. If
			 * provisioning committed more while we were reading, the new
			 * snapshot's revision stays below na_config's and the next cycle
			 * picks the rest up -- one extra cycle, no lost change. */
			if (mm_analysis_reload_dnsets(gen->analysis, gen->na_dsn,
			                              names, (uint32_t)n,
			                              mm_na_scope_high(&scope), errbuf, errlen)
			    == SWITCH_STATUS_SUCCESS) {
				rebuilt = 1;
				goto published;
			}
			/* The narrow path refuses anything it cannot express exactly.
			 * Falling back is the whole point of it being allowed to refuse. */
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO,
			                  "mmtel: scoped rebuild declined (%s), rebuilding everything\n",
			                  errbuf);
		}

		if (mm_analysis_reload(gen->analysis, gen->na_dsn, errbuf, errlen)
		    != SWITCH_STATUS_SUCCESS) {
			st = SWITCH_STATUS_FALSE;
			goto done;
		}
		rebuilt = 1;
	}

published:
	/* Report where we landed, not where the database was: after a scoped
	 * rebuild those are deliberately allowed to differ. */
	if (rebuilt)
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_NOTICE,
		                  "mmtel: number-analysis resynced, revision %lld -> %lld (db at %lld)\n",
		                  (long long)my_rev,
		                  (long long)mm_analysis_revision(gen->analysis),
		                  (long long)db_rev);

done:
	mm_config_release(gen);

	switch_mutex_lock(S.mutex);
	S.cycles++;
	S.last_attempt = switch_epoch_time_now(NULL);
	if (rebuilt) S.rebuilds++;
	if (st == SWITCH_STATUS_SUCCESS && cfg_rc >= 0) {
		S.last_ok = S.last_attempt;
		S.fail_run = 0;
		S.last_err[0] = '\0';
	} else {
		S.failures++;
		S.fail_run++;
		switch_copy_string(S.last_err, errbuf, sizeof(S.last_err));
	}
	switch_mutex_unlock(S.mutex);

	if (st != SWITCH_STATUS_SUCCESS) {
		/* Fail-closed: the previous index is still live and still serving.
		 * This is a staleness warning, not a call-affecting error. */
		switch_log_printf(SWITCH_CHANNEL_LOG,
		                  S.fail_run >= MM_SYNC_FAIL_WARN
		                      ? SWITCH_LOG_WARNING : SWITCH_LOG_DEBUG,
		                  "mmtel: sync failed (%d in a row): %s\n",
		                  S.fail_run, errbuf);
	}
	return st;
}

/* How long to sleep before the next cycle: the debounce deadline if one is
 * armed, otherwise the poll interval. */
static switch_interval_time_t next_wait_us(void)
{
	mm_cfg_gen_t *gen = mm_config_acquire();
	/* The shorter of the two: a long number-analysis poll must not delay a
	 * configuration change, and vice versa. Zero means disabled, so it never
	 * wins the minimum. */
	int poll_secs = 30;
	if (gen) {
		int a = gen->na_poll_secs, b = gen->cfg_poll_secs;
		if (a > 0 && b > 0)      poll_secs = a < b ? a : b;
		else if (a > 0)          poll_secs = a;
		else if (b > 0)          poll_secs = b;
		else                     poll_secs = 0;
	}
	switch_interval_time_t wait;
	if (gen) mm_config_release(gen);

	/* poll-interval="0" disables polling, but the thread must still wake for
	 * kicks, so it parks on a long timeout rather than forever. */
	wait = (switch_interval_time_t)(poll_secs > 0 ? poll_secs : 3600) * 1000000;

	switch_mutex_lock(S.mutex);
	if (S.deadline) {
		switch_time_t now = switch_micro_time_now();
		wait = S.deadline > now ? (switch_interval_time_t)(S.deadline - now) : 0;
	}
	switch_mutex_unlock(S.mutex);
	return wait;
}

static void *SWITCH_THREAD_FUNC sync_run(switch_thread_t *thread, void *obj)
{
	char err[256];
	(void)thread; (void)obj;

	while (S.running) {
		switch_interval_time_t wait = next_wait_us();

		switch_mutex_lock(S.mutex);
		if (S.running && wait > 0)
			switch_thread_cond_timedwait(S.cond, S.mutex, wait);
		S.kicked = 0;
		S.deadline = 0;
		switch_mutex_unlock(S.mutex);

		if (!S.running) break;
		sync_once(err, sizeof(err));
	}
	return NULL;
}

/* The payload is deliberately unused. Parsing it would make a future
 * provisioning system's message format a correctness dependency; ignoring it
 * means the message can never be wrong (§6.2). */
static void on_invalidate(const char *channel, const char *payload, void *user_data)
{
	(void)channel; (void)payload; (void)user_data;
	mm_sync_kick();
}

switch_status_t mm_sync_start(switch_memory_pool_t *pool)
{
	switch_threadattr_t *attr = NULL;

	memset(&S, 0, sizeof(S));
	switch_mutex_init(&S.mutex, SWITCH_MUTEX_NESTED, pool);
	switch_thread_cond_create(&S.cond, pool);
	S.running = 1;

	switch_threadattr_create(&attr, pool);
	switch_threadattr_detach_set(attr, 0);      /* joinable: stop() waits for it */
	switch_threadattr_stacksize_set(attr, SWITCH_THREAD_STACKSIZE);
	if (switch_thread_create(&S.thread, attr, sync_run, NULL, pool)
	    != SWITCH_STATUS_SUCCESS) {
		S.running = 0;
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_ERROR,
		                  "mmtel: cannot start the sync thread\n");
		return SWITCH_STATUS_FALSE;
	}
	{
		mm_cfg_gen_t *gen = mm_config_acquire();
		if (gen && !zstr(gen->cfg_channel))
			mm_redis_subscribe(gen->cfg_channel, on_invalidate, NULL);
		if (gen) mm_config_release(gen);
	}
	return SWITCH_STATUS_SUCCESS;
}

void mm_sync_stop(void)
{
	switch_status_t st;
	mm_redis_unsubscribe();
	if (!S.thread) return;
	switch_mutex_lock(S.mutex);
	S.running = 0;
	switch_thread_cond_signal(S.cond);
	switch_mutex_unlock(S.mutex);
	/* Join rather than detach: this .so is about to unmap, and a thread still
	 * executing sync_run() through freed code is the classic module-unload
	 * crash. */
	switch_thread_join(&st, S.thread);
	S.thread = NULL;
}

void mm_sync_kick(void)
{
	if (!S.running) return;
	switch_mutex_lock(S.mutex);
	if (!S.kicked) {
		mm_cfg_gen_t *gen = mm_config_acquire();
		int deb = 1000;
		if (gen) {
			deb = gen->na_debounce_ms < gen->cfg_debounce_ms
			    ? gen->na_debounce_ms : gen->cfg_debounce_ms;
		}
		if (gen) mm_config_release(gen);
		/* Leading-edge window: the first kick sets the deadline and later ones
		 * inside the window do not push it out. A rolling window would let a
		 * steady stream of invalidations starve the rebuild indefinitely. */
		S.kicked = 1;
		S.deadline = switch_micro_time_now() + (switch_time_t)deb * 1000;
		switch_thread_cond_signal(S.cond);
	}
	switch_mutex_unlock(S.mutex);
}

void mm_sync_now(char *errbuf, size_t errlen)
{
	sync_once(errbuf, errlen);
}

void mm_sync_status(switch_stream_handle_t *stream)
{
	time_t now = switch_epoch_time_now(NULL);
	char age[32];

	switch_mutex_lock(S.mutex);
	/* last-sync-age is the number a monitoring check alerts on: it is how far
	 * this node could be behind the database (§7.3). "never" means the node has
	 * not had a single successful cycle since load. */
	if (S.last_ok) switch_snprintf(age, sizeof(age), "%llds", (long long)(now - S.last_ok));
	else           switch_copy_string(age, "never", sizeof(age));

	stream->write_function(stream,
		"sync: thread=%s subscriber=%s last-sync-age=%s cycles=%u "
		"rebuilds=%u failures=%u fail-run=%d last-error=%s\n",
		S.running ? "running" : "stopped",
		mm_redis_sub_up() ? "up" : "down", age,
		S.cycles, S.rebuilds, S.failures, S.fail_run,
		S.last_err[0] ? S.last_err : "(none)");
	switch_mutex_unlock(S.mutex);
}
