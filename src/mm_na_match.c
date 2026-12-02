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

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "mm_na_match.h"

int mm_na_better(const mm_na_key_t *a, const mm_na_key_t *b)
{
	assert(a);
	if (!b) return 1;
	if (a->priority  != b->priority)  return a->priority  > b->priority;
	if (a->match_len != b->match_len) return a->match_len > b->match_len;
	return a->id < b->id;
}

int mm_na_range_match_len(const char *start, const char *end)
{
	int n = 0;
	while (start[n] && end[n] && start[n] == end[n]) n++;
	return n;
}

int mm_na_symbol(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c == '+') return 10;
	return -1;
}

/* Node index 0 is the root, so a child value of 0 unambiguously means "absent"
 * — the root can never be anyone's child. */
typedef struct {
	uint32_t    child[MM_NA_SYMBOLS];
	mm_na_key_t winner;
	int         has_winner;
} mm_na_trie_node_t;

struct mm_na_trie {
	mm_na_trie_node_t *nodes;
	uint32_t count;
	uint32_t cap;
};

mm_na_trie_t *mm_na_trie_new(void)
{
	mm_na_trie_t *t = calloc(1, sizeof(*t));
	if (!t) return NULL;
	t->cap = 64;
	t->nodes = calloc(t->cap, sizeof(*t->nodes));
	if (!t->nodes) { free(t); return NULL; }
	t->count = 1;                       /* node 0 = root */
	return t;
}

/* Returns the new node's index, or 0 on allocation failure (0 is never a
 * valid child index, so it doubles as the error value). */
static uint32_t trie_alloc_node(mm_na_trie_t *t)
{
	if (t->count == t->cap) {
		/* ponytail: cap doubling wraps above 2^31 nodes; unreachable at the
		 * expected 10^3-10^4 prefix population. */
		uint32_t ncap = t->cap * 2;
		mm_na_trie_node_t *n = realloc(t->nodes, (size_t)ncap * sizeof(*n));
		if (!n) return 0;
		memset(n + t->cap, 0, (size_t)(ncap - t->cap) * sizeof(*n));
		t->nodes = n;
		t->cap = ncap;
	}
	return t->count++;
}

int mm_na_trie_insert(mm_na_trie_t *t, const char *prefix, const mm_na_key_t *key)
{
	uint32_t cur = 0;
	const char *p;

	if (!t || !prefix || !*prefix || !key) return -1;

	/* Validate before allocating: a rejected prefix must not leave orphaned
	 * nodes wired into the trie. */
	for (p = prefix; *p; p++) {
		if (mm_na_symbol(*p) < 0) return -1;
	}

	for (p = prefix; *p; p++) {
		int s = mm_na_symbol(*p);
		if (!t->nodes[cur].child[s]) {
			/* Must land the new index in a local first: trie_alloc_node may
			 * realloc t->nodes, and C does not order the assignment's target
			 * address computation after the call. */
			uint32_t n = trie_alloc_node(t);
			if (!n) return -1;
			t->nodes[cur].child[s] = n;
		}
		cur = t->nodes[cur].child[s];
	}

	if (!t->nodes[cur].has_winner || mm_na_better(key, &t->nodes[cur].winner)) {
		t->nodes[cur].winner = *key;
		t->nodes[cur].has_winner = 1;
	}
	return 0;
}

int mm_na_trie_lookup(const mm_na_trie_t *t, const char *number, mm_na_key_t *out)
{
	uint32_t cur = 0;
	const char *p = number;
	int found = 0;

	if (!t || !number || !out) return 0;

	for (;;) {
		if (t->nodes[cur].has_winner &&
		    mm_na_better(&t->nodes[cur].winner, found ? out : NULL)) {
			*out = t->nodes[cur].winner;
			found = 1;
		}
		if (!*p) break;
		{
			int s = mm_na_symbol(*p);
			if (s < 0 || !t->nodes[cur].child[s]) break;
			cur = t->nodes[cur].child[s];
			p++;
		}
	}
	return found;
}

void mm_na_trie_free(mm_na_trie_t *t)
{
	if (!t) return;
	free(t->nodes);
	free(t);
}

struct mm_na_ranges {
	mm_na_range_t *seg;      /* disjoint, sorted by start */
	uint32_t count;
};

static int u64_cmp(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : (x > y ? 1 : 0);
}

mm_na_ranges_t *mm_na_ranges_build(const mm_na_range_t *in, uint32_t n)
{
	mm_na_ranges_t *out = calloc(1, sizeof(*out));
	uint64_t *pts = NULL;
	uint32_t npts = 0, i, j, uniq;

	if (!out) return NULL;
	if (!in || !n) return out;                /* valid empty set */

	/* Boundary sweep: every segment can only start at some range's start or
	 * just past some range's end. */
	pts = malloc((size_t)n * 2 * sizeof(*pts));
	if (!pts) { free(out); return NULL; }
	for (i = 0; i < n; i++) {
		if (in[i].start > in[i].end) continue;         /* drop inverted */
		pts[npts++] = in[i].start;
		if (in[i].end != UINT64_MAX) pts[npts++] = in[i].end + 1;
	}
	if (!npts) { free(pts); return out; }

	qsort(pts, npts, sizeof(*pts), u64_cmp);
	for (i = 1, uniq = 1; i < npts; i++) {
		if (pts[i] != pts[uniq - 1]) pts[uniq++] = pts[i];
	}

	out->seg = malloc((size_t)uniq * sizeof(*out->seg));
	if (!out->seg) { free(pts); free(out); return NULL; }

	/* ponytail: O(n * uniq) sweep. n is the per-dn-set range count (hundreds),
	 * and this runs at build time, off the call path. If range counts ever
	 * reach five figures, switch to a sorted sweep with an active-set heap. */
	for (i = 0; i < uniq; i++) {
		uint64_t lo = pts[i];
		/* The last boundary can only still be covered by a range ending at
		 * UINT64_MAX -- its end+1 boundary was skipped to avoid overflow.
		 * Every other terminal boundary is some range's end+1, which nothing
		 * covers, so the !best check below suppresses it. */
		uint64_t hi = (i + 1 < uniq) ? pts[i + 1] - 1 : UINT64_MAX;
		mm_na_key_t *best = NULL;
		mm_na_key_t  cur;

		/* The final boundary is an exclusive end marker unless a range
		 * actually terminates at UINT64_MAX; either way lo..hi below is
		 * validated by the covering test that follows. */
		for (j = 0; j < n; j++) {
			if (in[j].start > in[j].end) continue;
			if (in[j].start <= lo && lo <= in[j].end) {
				if (mm_na_better(&in[j].key, best)) {
					cur = in[j].key;
					best = &cur;
				}
			}
		}
		if (!best) continue;                  /* a gap between ranges */

		out->seg[out->count].start = lo;
		out->seg[out->count].end   = hi;
		out->seg[out->count].key   = cur;
		out->count++;
	}

	free(pts);
	return out;
}

int mm_na_ranges_lookup(const mm_na_ranges_t *r, uint64_t v, mm_na_key_t *out)
{
	int lo, hi;

	if (!r || !r->count || !out) return 0;

	lo = 0; hi = (int)r->count - 1;
	while (lo <= hi) {
		int mid = lo + (hi - lo) / 2;
		if (v < r->seg[mid].start)      hi = mid - 1;
		else if (v > r->seg[mid].end)   lo = mid + 1;
		else { *out = r->seg[mid].key; return 1; }
	}
	return 0;
}

void mm_na_ranges_free(mm_na_ranges_t *r)
{
	if (!r) return;
	free(r->seg);
	free(r);
}

int mm_na_plan_check_cycles(const int *fallback, int n, int *bad_plan)
{
	int i;

	if (!fallback || n <= 0) return 0;

	for (i = 0; i < n; i++) {
		int cur = i, steps;
		/* A chain that terminates does so within n hops. Anything longer is
		 * revisiting a plan, which is a cycle by definition — no visited-set
		 * allocation needed, and n is a handful of plans. */
		for (steps = 0; steps <= n; steps++) {
			int next = fallback[cur];
			if (next == -1) break;                 /* terminates cleanly */
			if (next < 0 || next >= n) {           /* dangling reference */
				if (bad_plan) *bad_plan = i;
				return -1;
			}
			cur = next;
			if (steps == n) {
				if (bad_plan) *bad_plan = i;
				return -1;
			}
		}
	}
	return 0;
}
