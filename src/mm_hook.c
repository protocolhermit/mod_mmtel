#include "mm_hook.h"
#include "mm_hook_json.h"
#include <curl/curl.h>

/* One reusable curl easy handle. Handles are pre-initialised and share a
 * CURLSH connection cache so no call pays DNS + TCP connect + TLS handshake:
 * a per-call curl_easy_init() would blow the latency budget on the first
 * packet. */
typedef struct {
	CURL *easy;
	int   busy;
} mm_hook_handle_t;

static struct {
	int                inited;
	switch_mutex_t    *mutex;
	CURLSH            *share;
	switch_mutex_t    *share_lock;
	mm_hook_handle_t  *handles;
	int                nhandles;
	switch_memory_pool_t *pool;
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
	int i, n;

	if (G.inited) return SWITCH_STATUS_SUCCESS;

	gen = mm_config_acquire();
	n = (gen && gen->hook.configured && gen->hook.pool_size > 0)
	    ? gen->hook.pool_size : 16;
	if (gen) mm_config_release(gen);

	switch_core_new_memory_pool(&G.pool);
	switch_mutex_init(&G.mutex,      SWITCH_MUTEX_NESTED, G.pool);
	switch_mutex_init(&G.share_lock, SWITCH_MUTEX_NESTED, G.pool);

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
