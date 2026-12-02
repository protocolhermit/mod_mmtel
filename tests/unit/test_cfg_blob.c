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

/* Round-trip and malformed-input tests for the config last-good blob codec.
 * The blob is what a node boots from when the config database is down, so a
 * silent field-shifting bug here surfaces as a misconfigured node during an
 * outage -- the worst possible moment. */
#include "../../src/mm_cfg_blob.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define MAXREC 32
/* 6 holds a full 'L' payload: list_id, seq, col0..col3 (MM_CFG_LIST_COLS=4
 * in mm_cfg_db.h). Sized independently here since this test file stays
 * FreeSWITCH-free too. */
static struct { char kind; char f[6][256]; int nf; } REC[MAXREC];
static int NREC;

static void sink(char kind, int nf, char f[][256], void *user)
{
	int i;
	(void)user;
	if (NREC >= MAXREC) return;
	REC[NREC].kind = kind;
	REC[NREC].nf = nf;
	for (i = 0; i < nf && i < 6; i++) {
		strncpy(REC[NREC].f[i], f[i], 255);
		REC[NREC].f[i][255] = '\0';
	}
	NREC++;
}

static void reset(void) { NREC = 0; memset(REC, 0, sizeof(REC)); }

static void test_roundtrip_param(void)
{
	char buf[4096];
	int n = 0;
	reset();
	n += mm_cfg_blob_put_revision(buf + n, sizeof(buf) - n, 7);
	n += mm_cfg_blob_put_param(buf + n, sizeof(buf) - n, "settings", "scscf-gateway", "scscf");
	n += mm_cfg_blob_put_section(buf + n, sizeof(buf) - n, "stir", 1);
	assert(n > 0);

	assert(mm_cfg_blob_read(buf, sink, NULL) == 0);
	assert(NREC == 3);
	assert(REC[0].kind == 'R' && strcmp(REC[0].f[0], "7") == 0);
	assert(REC[1].kind == 'P');
	assert(strcmp(REC[1].f[0], "settings") == 0);
	assert(strcmp(REC[1].f[1], "scscf-gateway") == 0);
	assert(strcmp(REC[1].f[2], "scscf") == 0);
	assert(REC[2].kind == 'S' && strcmp(REC[2].f[1], "1") == 0);
	printf("  roundtrip_param ok\n");
}

static void test_roundtrip_list_preserves_seq(void)
{
	char buf[4096];
	int n = 0;
	const char *cols_a[3] = { "visitedplmn-a.example", "lbo", "gw-a" };
	const char *cols_b[3] = { "visitedplmn-b.example", "trf", "gw-b" };
	reset();
	/* seq is the routing policy for cfg_roaming_visited: first match wins, so
	 * a codec that reordered or dropped seq would silently change routing. */
	n += mm_cfg_blob_put_list(buf + n, sizeof(buf) - n, 2, 20, cols_b, 3);
	n += mm_cfg_blob_put_list(buf + n, sizeof(buf) - n, 2, 10, cols_a, 3);

	assert(mm_cfg_blob_read(buf, sink, NULL) == 0);
	assert(NREC == 2);
	assert(REC[0].kind == 'L');
	assert(strcmp(REC[0].f[0], "2") == 0);    /* list id */
	assert(strcmp(REC[0].f[1], "20") == 0);   /* seq, as written */
	assert(strcmp(REC[0].f[2], "visitedplmn-b.example") == 0);
	assert(strcmp(REC[1].f[1], "10") == 0);
	printf("  roundtrip_list_preserves_seq ok\n");
}

static void test_roundtrip_list_full_row(void)
{
	char buf[4096];
	int n = 0;
	/* cfg_roaming_visited uses all MM_CFG_LIST_COLS=4 columns (match_expr,
	 * policy, route, anchor -- see mm_cfg_db.c). MM_CFG_BLOB_MAXF must be
	 * wide enough for kind+list_id+seq+4 cols or the last column (anchor)
	 * silently vanishes on every redis-fallback boot. */
	const char *cols[4] = { "visitedplmn-a.example", "lbo", "gw-a", "anchor-a" };
	reset();
	n += mm_cfg_blob_put_list(buf + n, sizeof(buf) - n, 2, 30, cols, 4);
	assert(n > 0);

	assert(mm_cfg_blob_read(buf, sink, NULL) == 0);
	assert(NREC == 1);
	assert(REC[0].kind == 'L');
	assert(REC[0].nf == 6);   /* list_id, seq, col0..col3 */
	assert(strcmp(REC[0].f[0], "2") == 0);
	assert(strcmp(REC[0].f[1], "30") == 0);
	assert(strcmp(REC[0].f[2], "visitedplmn-a.example") == 0);
	assert(strcmp(REC[0].f[3], "lbo") == 0);
	assert(strcmp(REC[0].f[4], "gw-a") == 0);
	assert(strcmp(REC[0].f[5], "anchor-a") == 0);   /* the column that was dropped */
	printf("  roundtrip_list_full_row ok\n");
}

static void test_value_containing_separator_is_rejected(void)
{
	char buf[512];
	/* A tab in a value would shift every field after it. Refusing to write is
	 * the only safe answer: a truncated blob fails loudly at boot, a shifted
	 * one boots a wrong configuration. */
	assert(mm_cfg_blob_put_param(buf, sizeof(buf), "media", "ringback.tone",
	                             "tone\tstream") == -1);
	assert(mm_cfg_blob_put_param(buf, sizeof(buf), "media", "ringback.tone",
	                             "tone\nstream") == -1);
	printf("  value_containing_separator_is_rejected ok\n");
}

static void test_truncation_is_reported(void)
{
	char buf[8];
	assert(mm_cfg_blob_put_param(buf, sizeof(buf), "settings",
	                             "scscf-gateway", "scscf") == -1);
	printf("  truncation_is_reported ok\n");
}

static void test_malformed_input_rejected(void)
{
	reset();
	/* Too few fields for its kind. Booting from a half-written blob is the
	 * scenario this guards. */
	assert(mm_cfg_blob_read("P\tsettings\n", sink, NULL) == -1);
	reset();
	assert(mm_cfg_blob_read("Z\tunknown\tkind\n", sink, NULL) == -1);
	reset();
	assert(mm_cfg_blob_read("", sink, NULL) == 0);   /* empty is valid, just empty */
	assert(NREC == 0);
	printf("  malformed_input_rejected ok\n");
}

int main(void)
{
	printf("test_cfg_blob:\n");
	test_roundtrip_param();
	test_roundtrip_list_preserves_seq();
	test_roundtrip_list_full_row();
	test_value_containing_separator_is_rejected();
	test_truncation_is_reported();
	test_malformed_input_rejected();
	printf("test_cfg_blob: all assertions passed\n");
	return 0;
}
