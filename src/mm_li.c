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

#include "mm_li.h"
#include "mm_redis.h"
#include "mm_profile.h"
#include <switch_json.h>
#include <ctype.h>

static volatile uint32_t g_iri = 0, g_cc = 0;
void mm_li_counts(uint32_t *iri, uint32_t *cc) { if (iri) *iri = g_iri; if (cc) *cc = g_cc; }

static void li_key(const char *impu, char *buf, size_t len)
{
    switch_snprintf(buf, len, "%s:li:%s", mm_redis_prefix(), impu);
}

/* liid becomes part of a sink filename and a Redis key value -> strict alnum/-/_ , bounded. */
static int liid_safe(const char *s)
{
    size_t i;
    if (zstr(s)) return 0;
    for (i = 0; s[i]; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '-' && s[i] != '_') return 0;
    return i > 0 && i < 64;
}

/* endpoint refs are echoed into the warrant JSON -> reject anything that could break the JSON. */
static int ref_safe(const char *s)
{
    return zstr(s) || s[strcspn(s, "\"{}\\\r\n\t ")] == '\0';
}

switch_status_t mm_li_warrant_add(mm_cfg_gen_t *gen, const char *impu, const char *liid,
                                  const char *scope, const char *x2, const char *x3)
{
    char cimpu[256], key[384], val[512];
    const char *sc = (scope && !strcasecmp(scope, "iri+cc")) ? "iri+cc" : "iri";
    (void)gen;
    if (zstr(impu) || !liid_safe(liid) || !ref_safe(x2) || !ref_safe(x3))
        return SWITCH_STATUS_FALSE;
    mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
    li_key(cimpu, key, sizeof(key));
    switch_snprintf(val, sizeof(val),
        "{\"liid\":\"%s\",\"scope\":\"%s\",\"x2\":\"%s\",\"x3\":\"%s\",\"added\":%ld}",
        liid, sc, zstr(x2) ? "" : x2, zstr(x3) ? "" : x3, (long)switch_epoch_time_now(NULL));
    return mm_redis_setex(key, 0, val);   /* ttl=0 -> plain SET; a warrant persists until revoked */
}

switch_status_t mm_li_warrant_remove(const char *impu)
{
    char cimpu[256], key[384];
    if (zstr(impu)) return SWITCH_STATUS_FALSE;
    mm_profile_canonicalize_impu(impu, cimpu, sizeof(cimpu));
    li_key(cimpu, key, sizeof(key));
    return mm_redis_del(key);
}

void mm_li_warrant_list(switch_stream_handle_t *stream)
{
    char pat[64], keys[256][256];
    int n, i;
    size_t skip = strlen(mm_redis_prefix()) + 4;   /* "<prefix>" + ":li:" */
    switch_snprintf(pat, sizeof(pat), "%s:li:*", mm_redis_prefix());
    n = mm_redis_scan(pat, keys, 256);
    if (n < 0) { stream->write_function(stream, "-ERR redis unavailable\n"); return; }
    for (i = 0; i < n; i++) {
        char *val = NULL;
        const char *impu = keys[i] + (strlen(keys[i]) > skip ? skip : 0);
        if (mm_redis_get(keys[i], &val) == SWITCH_STATUS_SUCCESS && val) {
            cJSON *j = cJSON_Parse(val), *f;
            const char *liid = (j && (f = cJSON_GetObjectItem(j, "liid")) && f->valuestring) ? f->valuestring : "-";
            const char *sc   = (j && (f = cJSON_GetObjectItem(j, "scope")) && f->valuestring) ? f->valuestring : "-";
            stream->write_function(stream, "warrant impu=%s liid=%s scope=%s\n", impu, liid, sc);
            if (j) cJSON_Delete(j);
        }
        switch_safe_free(val);
    }
    stream->write_function(stream, "warrants: %d\n", n);
}

int mm_li_warrant_count(void)
{
    char pat[64], keys[256][256];
    int n;
    switch_snprintf(pat, sizeof(pat), "%s:li:*", mm_redis_prefix());
    n = mm_redis_scan(pat, keys, 256);
    return n < 0 ? 0 : n;
}

mm_li_scope_t mm_li_check(mm_cfg_gen_t *gen, const char *served_impu,
                          const char *peer_impu, mm_li_warrant_t *out)
{
    char key[384], *val = NULL;
    const char *hit = NULL;
    cJSON *j, *f;
    memset(out, 0, sizeof(*out));

    if (!gen->li.configured) return MM_LI_NONE;   /* inert: no redis touched */

    if (!zstr(served_impu)) {
        li_key(served_impu, key, sizeof(key));
        if (mm_redis_get(key, &val) == SWITCH_STATUS_SUCCESS && val) hit = served_impu;
    }
    if (!hit && !zstr(peer_impu)) {
        switch_safe_free(val);
        li_key(peer_impu, key, sizeof(key));
        if (mm_redis_get(key, &val) == SWITCH_STATUS_SUCCESS && val) hit = peer_impu;
    }
    if (!hit) { switch_safe_free(val); return MM_LI_NONE; }   /* miss OR redis-down: fail-open */

    j = cJSON_Parse(val);
    switch_safe_free(val);
    if (!j) return MM_LI_NONE;
    if ((f = cJSON_GetObjectItem(j, "liid")) && f->valuestring) switch_copy_string(out->liid, f->valuestring, sizeof(out->liid));
    if ((f = cJSON_GetObjectItem(j, "x2"))   && f->valuestring) switch_copy_string(out->x2_ref, f->valuestring, sizeof(out->x2_ref));
    if ((f = cJSON_GetObjectItem(j, "x3"))   && f->valuestring) switch_copy_string(out->x3_ref, f->valuestring, sizeof(out->x3_ref));
    f = cJSON_GetObjectItem(j, "scope");
    out->scope = (f && f->valuestring && !strcasecmp(f->valuestring, "iri+cc")) ? MM_LI_IRI_CC : MM_LI_IRI;
    cJSON_Delete(j);
    return out->scope;
}

static void iri_from_event(switch_event_t *event, const char *evname)
{
    const char *liid = switch_event_get_header(event, "variable_mmtel_li_liid");
    mm_cfg_gen_t *gen;
    if (zstr(liid)) return;              /* not a warranted call */
    if (!(gen = mm_config_acquire())) return;
    mm_li_iri(gen, liid, evname, event);
    mm_config_release(gen);
}

switch_status_t mm_li_cc_attach(switch_core_session_t *session, mm_cfg_gen_t *gen,
                                const mm_li_warrant_t *w)
{
    char path[600];
    if (!gen->li.configured || w->scope != MM_LI_IRI_CC) return SWITCH_STATUS_FALSE;
    g_cc++;

    if (!strcasecmp(gen->li.mode, "external"))          /* seam: real X3 delivery stub */
        switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
            "MM_LI x3 mode=external not-configured\n");

    if (zstr(gen->li.cc_sink)) {                        /* no sink -> marker-only, regulatory gap logged */
        switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
            "MM_LI cc no sink configured, marker-only\n");
        return SWITCH_STATUS_FALSE;
    }
    switch_snprintf(path, sizeof(path), "%s/%s-%s.wav", gen->li.cc_sink, w->liid,
        switch_core_session_get_uuid(session));
    if (switch_ivr_record_session(session, path, 0, NULL) != SWITCH_STATUS_SUCCESS) {
        switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_WARNING,
            "MM_LI cc record start failed (%s) — call unaffected\n", path);
        return SWITCH_STATUS_FALSE;         /* never fails the call: CC gap surfaced, call completes */
    }
    switch_log_printf(SWITCH_CHANNEL_SESSION_LOG(session), SWITCH_LOG_DEBUG,
        "MM_LI cc liid=%s sink=%s\n", w->liid, path);
    return SWITCH_STATUS_SUCCESS;
}

void mm_li_on_answer(switch_event_t *event) { iri_from_event(event, "answer"); }
void mm_li_on_hangup(switch_event_t *event) { iri_from_event(event, "teardown"); }

void mm_li_iri_ch(switch_core_session_t *session, mm_cfg_gen_t *gen, const char *event)
{
    switch_channel_t *ch = switch_core_session_get_channel(session);
    const char *liid = switch_channel_get_variable(ch, "mmtel_li_liid");
    if (zstr(liid)) return;              /* not a warranted call */
    mm_li_iri(gen, liid, event, NULL);
}

void mm_li_iri(mm_cfg_gen_t *gen, const char *liid, const char *event, switch_event_t *src)
{
    char path[512];
    (void)src;
    if (!gen->li.configured || zstr(liid)) return;
    g_iri++;

    if (!strcasecmp(gen->li.mode, "external"))          /* seam: log + fall through to local sink */
        switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG, "MM_LI x2 mode=external not-configured\n");

    if (!zstr(gen->li.iri_sink)) {
        /* Best-effort append to the local IRI sink. Plain stdio: switch_file_open() requires a
         * valid APR pool (NULL segfaults), and a short text append needs no FS file wrapper. */
        FILE *fp;
        switch_snprintf(path, sizeof(path), "%s/%s.iri", gen->li.iri_sink, liid);
        if ((fp = fopen(path, "a"))) {
            fprintf(fp, "%" SWITCH_TIME_T_FMT " liid=%s event=%s\n",
                    switch_epoch_time_now(NULL), liid, event);
            fclose(fp);
        } else {
            switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_WARNING,
                "MM_LI iri sink unwritable (%s), marker-only\n", path);   /* degrade, never fail the call */
        }
    }
    switch_log_printf(SWITCH_CHANNEL_LOG, SWITCH_LOG_DEBUG, "MM_LI iri liid=%s event=%s\n", liid, event);
}
