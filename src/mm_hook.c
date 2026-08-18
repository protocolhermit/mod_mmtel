#include "mm_hook.h"
#include "mm_hook_json.h"
#include "mm_hook_breaker.h"
#include <curl/curl.h>

/* One reusable curl easy handle. Handles are pre-initialised and share a
 * CURLSH connection cache so no call pays DNS + TCP connect + TLS handshake:
 * a per-call curl_easy_init() would blow the latency budget on the first
 * packet. */
typedef struct {
	CURL *easy;
	int   busy;
} mm_hook_handle_t;

/* Per-point runtime state: the circuit breaker plus counters Task 11 renders.
 * Defined ahead of G (not "after", as a literal read of the plan would put
 * it) since G embeds a stats[] array of this type. */
typedef struct {
	mm_hook_breaker_t brk;
	unsigned calls, failures, timeouts, rejected_plans;
	switch_time_t total_us, max_us;
} mm_hook_stats_t;

static struct {
	int                inited;
	switch_mutex_t    *mutex;
	CURLSH            *share;
	switch_mutex_t    *share_lock;
	mm_hook_handle_t  *handles;
	int                nhandles;
	switch_memory_pool_t *pool;
	mm_hook_stats_t    stats[MM_HOOK_POINT_MAX];
	switch_mutex_t    *stats_lock;
} G;

/* Bounded response accumulator. A handler returning an unbounded body must not
 * be able to exhaust module memory, so the write callback refuses overflow
 * rather than growing. */
typedef struct {
	char  *buf;
	size_t len;
	size_t cap;
	int    overflow;
} mm_hook_sink_t;

static size_t sink_write(void *ptr, size_t sz, size_t nm, void *userp)
{
	mm_hook_sink_t *s = (mm_hook_sink_t *)userp;
	size_t n = sz * nm;
	if (s->overflow) return 0;
	if (s->len + n >= s->cap) { s->overflow = 1; return 0; }
	memcpy(s->buf + s->len, ptr, n);
	s->len += n;
	s->buf[s->len] = '\0';
	return n;
}

static void share_lock_cb(CURL *h, curl_lock_data d, curl_lock_access a, void *u)
{
	(void)h; (void)d; (void)a; (void)u;
	switch_mutex_lock(G.share_lock);
}
static void share_unlock_cb(CURL *h, curl_lock_data d, void *u)
{
	(void)h; (void)d; (void)u;
	switch_mutex_unlock(G.share_lock);
}

static CURL *handle_acquire(int *slot)
{
	int i;
	switch_mutex_lock(G.mutex);
	for (i = 0; i < G.nhandles; i++) {
		if (G.handles[i].easy && !G.handles[i].busy) {
			G.handles[i].busy = 1;
			switch_mutex_unlock(G.mutex);
			*slot = i;
			return G.handles[i].easy;
		}
	}
	switch_mutex_unlock(G.mutex);
	*slot = -1;
	return NULL;   /* every handle busy, or the pool is entirely inert (OOM at init) */
}

static void handle_release(int slot)
{
	if (slot < 0) return;
	switch_mutex_lock(G.mutex);
	G.handles[slot].busy = 0;
	switch_mutex_unlock(G.mutex);
}

switch_status_t mm_hook_init(void)
{
	mm_cfg_gen_t *gen;
	int i, n, p;

	if (G.inited) return SWITCH_STATUS_SUCCESS;

	gen = mm_config_acquire();
	n = (gen && gen->hook.configured && gen->hook.pool_size > 0)
	    ? gen->hook.pool_size : 16;

	switch_core_new_memory_pool(&G.pool);
	switch_mutex_init(&G.mutex,      SWITCH_MUTEX_NESTED, G.pool);
	switch_mutex_init(&G.share_lock, SWITCH_MUTEX_NESTED, G.pool);
	switch_mutex_init(&G.stats_lock, SWITCH_MUTEX_NESTED, G.pool);

	/* One breaker per hook point, seeded from the config generation that is
	 * live at init time (mm_hook_init() runs after the first
	 * mm_config_load_and_swap(), so this is the real, DB-loaded config, not
	 * an empty bootstrap generation). A later config reload does not retune
	 * an already-running breaker's threshold/cooldown -- reconfiguring live
	 * breaker state is out of scope here (no task in this plan wires hook
	 * reload back into mm_hook.c yet). */
	for (p = 0; p < MM_HOOK_POINT_MAX; p++) {
		const mm_hook_point_cfg_t *c = gen ? &gen->hook.entries[p] : NULL;
		mm_hook_breaker_init(&G.stats[p].brk,
			c ? c->breaker_threshold : 5,
			c ? c->breaker_cooldown_secs : 30);
	}
	if (gen) mm_config_release(gen);

	/* Global curl init is process-wide; FreeSWITCH may already have done it,
	 * but curl_global_init is refcounted so calling it here is correct. */
	curl_global_init(CURL_GLOBAL_DEFAULT);

	G.share = curl_share_init();
	curl_share_setopt(G.share, CURLSHOPT_LOCKFUNC,   share_lock_cb);
	curl_share_setopt(G.share, CURLSHOPT_UNLOCKFUNC, share_unlock_cb);
	curl_share_setopt(G.share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
	curl_share_setopt(G.share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
	curl_share_setopt(G.share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);

	G.handles  = switch_core_alloc(G.pool, sizeof(mm_hook_handle_t) * n);
	G.nhandles = n;
	for (i = 0; i < n; i++) {
		CURL *e = curl_easy_init();
		G.handles[i].easy = e;
		G.handles[i].busy = 0;
		if (!e) {
			switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
				"MM_HOOK curl_easy_init failed for pool slot %d (OOM?), pool effectively size %d\n",
				i, n - 1);
			continue;   /* OOM: leave the slot inert, cleanup handles it */
		}
		curl_easy_setopt(e, CURLOPT_SHARE, G.share);
		/* Mandatory: libcurl's default SIGALRM-based DNS timeout is not
		 * thread-safe and will corrupt a multithreaded FreeSWITCH. */
		curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
		curl_easy_setopt(e, CURLOPT_TCP_KEEPALIVE, 1L);
		curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, sink_write);
	}
	G.inited = 1;
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_INFO,
		"MM_HOOK init pool=%d\n", n);
	return SWITCH_STATUS_SUCCESS;
}

void mm_hook_shutdown(void)
{
	int i, waited, busy = 0;

	if (!G.inited) return;
	G.inited = 0;   /* stop new acquisitions before we start tearing down */

	/* Module unload only happens once FreeSWITCH has released every session
	 * that could be holding a handle, so this should already be idle; the
	 * bounded wait is belt-and-braces against a straggling in-flight POST,
	 * not a load-bearing scheduler. */
	for (waited = 0; waited < 50; waited++) {
		busy = 0;
		switch_mutex_lock(G.mutex);
		for (i = 0; i < G.nhandles; i++) if (G.handles[i].busy) busy++;
		switch_mutex_unlock(G.mutex);
		if (!busy) break;
		switch_yield(100000); /* 100ms */
	}
	if (waited >= 50 && busy > 0)
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"MM_HOOK shutdown: %d handle(s) still in flight after 5s wait, "
			"cleaning up anyway (possible use-after-free if a request is still running -- "
			"check cfg_hook.timeout_ms is not configured above 5000ms)\n", busy);

	for (i = 0; i < G.nhandles; i++)
		if (G.handles[i].easy) curl_easy_cleanup(G.handles[i].easy);
	if (G.share) curl_share_cleanup(G.share);
	curl_global_cleanup();
	if (G.pool) switch_core_destroy_memory_pool(&G.pool);
	memset(&G, 0, sizeof(G));
}

/* POSTs req_json, writing the body into resp (caller-owned, cap bytes).
 * Returns SWITCH_STATUS_SUCCESS only on HTTP 2xx with a body that fit. */
switch_status_t mm_hook_http_post(const mm_hook_point_cfg_t *cfg,
                                  const char *req_json,
                                  char *resp, size_t cap)
{
	CURL *e;
	int slot;
	CURLcode rc;
	long http = 0;
	struct curl_slist *hdrs = NULL;
	mm_hook_sink_t sink;
	switch_status_t st = SWITCH_STATUS_FALSE;

	if (!G.inited) return SWITCH_STATUS_FALSE;
	e = handle_acquire(&slot);
	if (!e) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"MM_HOOK pool exhausted\n");
		return SWITCH_STATUS_FALSE;
	}

	sink.buf = resp; sink.len = 0; sink.cap = cap; sink.overflow = 0;
	resp[0] = '\0';

	hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
	/* Suppresses the 100-continue round trip, which every vendor-XML-sized
	 * body would otherwise pay. */
	hdrs = curl_slist_append(hdrs, "Expect:");

	curl_easy_setopt(e, CURLOPT_URL, cfg->url);
	curl_easy_setopt(e, CURLOPT_POST, 1L);
	curl_easy_setopt(e, CURLOPT_POSTFIELDS, req_json);
	curl_easy_setopt(e, CURLOPT_POSTFIELDSIZE, (long)strlen(req_json));
	curl_easy_setopt(e, CURLOPT_HTTPHEADER, hdrs);
	curl_easy_setopt(e, CURLOPT_WRITEDATA, &sink);
	curl_easy_setopt(e, CURLOPT_TIMEOUT_MS, (long)cfg->timeout_ms);
	curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT_MS, (long)cfg->connect_timeout_ms);

	rc = curl_easy_perform(e);
	curl_easy_getinfo(e, CURLINFO_RESPONSE_CODE, &http);
	curl_slist_free_all(hdrs);
	handle_release(slot);

	if (rc != CURLE_OK) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"MM_HOOK http error url=%s: %s\n", cfg->url, curl_easy_strerror(rc));
	} else if (sink.overflow) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"MM_HOOK response exceeded max_response_bytes=%d\n",
			cfg->max_response_bytes);
	} else if (http < 200 || http > 299) {
		switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
			"MM_HOOK http status=%ld url=%s\n", http, cfg->url);
	} else {
		st = SWITCH_STATUS_SUCCESS;
	}
	return st;
}

static const mm_hook_driver_t DRV_HTTP = { "http", mm_hook_http_post };
static const mm_hook_driver_t DRV_NONE = { "none", NULL };

const mm_hook_driver_t *mm_hook_driver_for(const char *name)
{
	if (!zstr(name) && !strcasecmp(name, "http")) return &DRV_HTTP;
	return &DRV_NONE;
}

/* Applies the configured failure behaviour. FAIL_OPEN leaves the channel
 * untouched so the pipeline proceeds as if no hook were configured. */
static void apply_fail_policy(switch_core_session_t *session,
                              const mm_hook_point_cfg_t *cfg,
                              mm_hook_point_t point, const char *why)
{
	switch_channel_t *ch = switch_core_session_get_channel(session);
	if (cfg->fail_open) {
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"MM_HOOK point=%s fail-open (%s)\n", mm_hook_point_name(point), why);
		return;
	}
	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
		"MM_HOOK point=%s fail-closed code=%d (%s)\n",
		mm_hook_point_name(point), cfg->fail_code, why);
	{	char resp[32];
		switch_snprintf(resp, sizeof(resp), "%d", cfg->fail_code);
		switch_core_session_execute_application(session, "respond", resp);
	}
	switch_channel_hangup(ch, SWITCH_CAUSE_NORMAL_TEMPORARY_FAILURE);
}

/* Logs a breaker state transition at WARNING if before != after. The breaker
 * itself (mm_hook_breaker.c) is deliberately FreeSWITCH-free and cannot log,
 * so every call site that can flip its state must diff and report here --
 * that includes mm_hook_breaker_allow() (OPEN -> HALF_OPEN, admitting a
 * probe) as well as mm_hook_breaker_record(), not just the latter. */
static void log_breaker_transition(mm_hook_point_t point, mm_hook_breaker_t *brk,
                                   mm_brk_state_t before, mm_brk_state_t after)
{
	if (before == after) return;
	switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
		"MM_HOOK point=%s breaker %s -> %s (consecutive=%d)\n",
		mm_hook_point_name(point),
		mm_hook_breaker_state_name(before),
		mm_hook_breaker_state_name(after), brk->consecutive);
}

switch_status_t mm_hook_invoke(switch_core_session_t *session, mm_cfg_gen_t *gen,
                               mm_hook_point_t point, const char *raw_xml,
                               mm_hook_plan_t *out)
{
	const mm_hook_point_cfg_t *cfg;
	const mm_hook_driver_t *drv;
	mm_hook_stats_t *st;
	char *req = NULL, *resp = NULL;
	switch_status_t rc = SWITCH_STATUS_FALSE;
	switch_time_t t0, dt;
	mm_hook_err_t perr;
	mm_brk_state_t before, after;
	long now;

	memset(out, 0, sizeof(*out));
	if (!G.inited || !gen || !gen->hook.configured) return SWITCH_STATUS_FALSE;
	if (point < 0 || point >= MM_HOOK_POINT_MAX)     return SWITCH_STATUS_FALSE;

	cfg = &gen->hook.entries[point];
	if (!cfg->enabled) return SWITCH_STATUS_FALSE;   /* inert, not a failure */

	drv = mm_hook_driver_for(cfg->driver);
	if (!drv->post) return SWITCH_STATUS_FALSE;      /* driver "none" */

	st  = &G.stats[point];
	now = (long)switch_epoch_time_now(NULL);

	switch_mutex_lock(G.stats_lock);
	before = st->brk.state;
	if (!mm_hook_breaker_allow(&st->brk, now)) {
		switch_mutex_unlock(G.stats_lock);
		/* Breaker open: skip the network entirely and go straight to policy.
		 * This is the whole point -- no call pays the timeout. */
		apply_fail_policy(session, cfg, point, "breaker-open");
		return SWITCH_STATUS_FALSE;
	}
	after = st->brk.state;   /* allow() itself can flip OPEN -> HALF_OPEN */
	st->calls++;
	switch_mutex_unlock(G.stats_lock);
	log_breaker_transition(point, &st->brk, before, after);

	req = mm_hook_json_build_request(session, point, cfg, gen->st.node_id,
	                                 raw_xml, 0, NULL);
	if (!req) { apply_fail_policy(session, cfg, point, "request-build-failed");
	            goto done; }

	resp = malloc((size_t)cfg->max_response_bytes + 1);
	if (!resp) { apply_fail_policy(session, cfg, point, "alloc-failed"); goto done; }

	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
		"MM_HOOK point=%s req=%s\n", mm_hook_point_name(point), req);

	t0 = switch_time_now();
	rc = drv->post(cfg, req, resp, (size_t)cfg->max_response_bytes);
	dt = switch_time_now() - t0;

	switch_mutex_lock(G.stats_lock);
	st->total_us += dt;
	if (dt > st->max_us) st->max_us = dt;
	if (rc != SWITCH_STATUS_SUCCESS) {
		st->failures++;
		if (dt >= (switch_time_t)cfg->timeout_ms * 1000) st->timeouts++;
	}
	before = st->brk.state;
	mm_hook_breaker_record(&st->brk, rc == SWITCH_STATUS_SUCCESS, now);
	after = st->brk.state;
	switch_mutex_unlock(G.stats_lock);
	log_breaker_transition(point, &st->brk, before, after);

	if (rc != SWITCH_STATUS_SUCCESS) {
		apply_fail_policy(session, cfg, point, "transport-failure");
		goto done;
	}

	switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
		"MM_HOOK point=%s rsp=%s (%" SWITCH_TIME_T_FMT "us)\n",
		mm_hook_point_name(point), resp, dt);

	perr = mm_hook_json_parse_plan(resp, out);
	if (perr != MM_HOOK_OK) {
		switch_mutex_lock(G.stats_lock);
		st->rejected_plans++;
		switch_mutex_unlock(G.stats_lock);
		switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
			"MM_HOOK point=%s plan rejected: %s\n",
			mm_hook_point_name(point), mm_hook_err_str(perr));
		/* A malformed plan is a handler failure, so the same policy applies
		 * as an unreachable handler -- otherwise FAIL_CLOSED would be a lie. */
		apply_fail_policy(session, cfg, point, mm_hook_err_str(perr));
		rc = SWITCH_STATUS_FALSE;
		goto done;
	}
	rc = SWITCH_STATUS_SUCCESS;

done:
	switch_safe_free(req);
	switch_safe_free(resp);
	return rc;
}

/* Applies the regex form of MODIFY_HEADER using the already-linked PCRE.
 * Falls back to leaving the header untouched when the pattern does not
 * compile or match -- a bad regex from a handler must not drop a call. */
static void modify_header_regex(switch_channel_t *ch, const mm_hook_action_t *a)
{
	char var[160], out[MM_HOOK_VALUE_MAX];
	const char *cur;
	switch_regex_t *re = NULL;
	int ovector[30];
	int matches;

	switch_snprintf(var, sizeof(var), "sip_h_%s", a->name);
	cur = switch_channel_get_variable(ch, var);
	if (zstr(cur)) cur = switch_channel_get_variable(ch, a->name);
	if (zstr(cur)) return;

	matches = switch_regex_perform(cur, a->regex, &re, ovector,
	                               sizeof(ovector) / sizeof(ovector[0]));
	if (matches > 0) {
		switch_perform_substitution(re, matches, a->replace, cur, out, sizeof(out), ovector);
		switch_snprintf(var, sizeof(var), "sip_rh_%s", a->name);
		switch_channel_set_variable(ch, var, out);
	}
	switch_regex_safe_free(re);
}

static void apply_one(switch_core_session_t *session, const mm_hook_action_t *a)
{
	switch_channel_t *ch = switch_core_session_get_channel(session);
	char var[160];

	switch (a->type) {
	case MM_HOOK_ACT_ADD_HEADER:
		switch_snprintf(var, sizeof(var), "sip_h_%s", a->name);
		switch_channel_set_variable(ch, var, a->value);
		break;

	case MM_HOOK_ACT_MODIFY_HEADER:
		if (*a->regex) { modify_header_regex(ch, a); }
		else {
			switch_snprintf(var, sizeof(var), "sip_rh_%s", a->name);
			switch_channel_set_variable(ch, var, a->value);
		}
		break;

	case MM_HOOK_ACT_REMOVE_HEADER:
		switch_snprintf(var, sizeof(var), "sip_rh_%s", a->name);
		switch_channel_set_variable(ch, var, "");
		break;

	case MM_HOOK_ACT_SET_VARIABLE:
		switch_channel_set_variable(ch, a->name, a->value);
		break;

	case MM_HOOK_ACT_EXPORT_VARIABLE:
		switch_channel_export_variable(ch, a->name, a->value, SWITCH_EXPORT_VARS_VARIABLE);
		break;

	default:
		break;   /* terminals handled by the caller; reserved types ignored */
	}
}

mm_hook_term_t mm_hook_apply(switch_core_session_t *session, mm_hook_point_t point,
                             const mm_hook_plan_t *plan)
{
	switch_channel_t *ch = switch_core_session_get_channel(session);
	int i, term_idx;

	if (!plan || plan->n <= 0) return MM_HOOK_TERM_CONTINUE;

	term_idx = mm_hook_plan_terminal_index(plan);

	/* Mutations first, in array order, stopping at the terminal action.
	 * Actions after a terminal one are ignored (spec 4.2 rule 2). */
	for (i = 0; i < plan->n; i++) {
		const mm_hook_action_t *a = &plan->a[i];
		if (term_idx >= 0 && i > term_idx) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
				"MM_HOOK ignoring %s after terminal action\n", mm_hook_act_name(a->type));
			continue;
		}
		if (mm_hook_act_is_terminal(a->type)) continue;
		if (!mm_hook_act_legal_at(a->type, point)) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
				"MM_HOOK %s not legal at %s, skipped\n",
				mm_hook_act_name(a->type), mm_hook_point_name(point));
			continue;
		}
		apply_one(session, a);
	}

	if (term_idx < 0) return MM_HOOK_TERM_CONTINUE;   /* implicit CONTINUE */

	{
		const mm_hook_action_t *t = &plan->a[term_idx];

		if (!mm_hook_act_legal_at(t->type, point)) {
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
				"MM_HOOK terminal %s not legal at %s, treating as CONTINUE\n",
				mm_hook_act_name(t->type), mm_hook_point_name(point));
			return MM_HOOK_TERM_CONTINUE;
		}

		switch (t->type) {
		case MM_HOOK_ACT_CONTINUE:
			return MM_HOOK_TERM_CONTINUE;

		case MM_HOOK_ACT_DROP:
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO,
				"MM_HOOK point=%s action=DROP\n", mm_hook_point_name(point));
			switch_channel_hangup(ch, SWITCH_CAUSE_CALL_REJECTED);
			return MM_HOOK_TERM_STOP;

		case MM_HOOK_ACT_REJECT: {
			char resp[128];
			switch_snprintf(resp, sizeof(resp), "%d %s", t->code,
				zstr(t->value) ? "Declined" : t->value);
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO,
				"MM_HOOK point=%s action=REJECT %s\n", mm_hook_point_name(point), resp);
			switch_core_session_execute_application(session, "respond", resp);
			switch_channel_hangup(ch, SWITCH_CAUSE_CALL_REJECTED);
			return MM_HOOK_TERM_STOP;
		}

		case MM_HOOK_ACT_FORWARD:
			/* Consumed by mm_services_route(), which prefers this over its
			 * own CDIV target. Routing stays in one place. */
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO,
				"MM_HOOK point=%s action=FORWARD target=%s\n",
				mm_hook_point_name(point), t->target);
			switch_channel_set_variable(ch, "mmtel_hook_forward", t->target);
			return MM_HOOK_TERM_CONTINUE;

		case MM_HOOK_ACT_REDIRECT:
			switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_INFO,
				"MM_HOOK point=%s action=REDIRECT target=%s\n",
				mm_hook_point_name(point), t->target);
			switch_core_session_execute_application(session, "redirect", t->target);
			return MM_HOOK_TERM_STOP;

		case MM_HOOK_ACT_PLAY_MEDIA_THEN_CONTINUE:
			switch_channel_pre_answer(ch);
			switch_core_session_execute_application(session, "playback", t->target);
			return MM_HOOK_TERM_CONTINUE;

		default:
			return MM_HOOK_TERM_CONTINUE;
		}
	}
}

mm_hook_term_t mm_hook_run(switch_core_session_t *session, mm_cfg_gen_t *gen,
                           mm_hook_point_t point, const char *raw_xml)
{
	mm_hook_plan_t plan;
	switch_channel_t *ch = switch_core_session_get_channel(session);

	if (mm_hook_invoke(session, gen, point, raw_xml, &plan) != SWITCH_STATUS_SUCCESS) {
		/* No plan. FAIL_CLOSED may have hung the channel up already, so the
		 * channel state -- not the return code -- decides whether to go on. */
		return switch_channel_ready(ch) ? MM_HOOK_TERM_CONTINUE : MM_HOOK_TERM_STOP;
	}
	return mm_hook_apply(session, point, &plan);
}
