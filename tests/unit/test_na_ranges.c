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

/* Standalone unit test for range overlap flattening.
 * Overlapping ranges must decompose into disjoint segments, each carrying
 * the single winning key by mm_na_better(). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../../src/mm_na_match.h"

static mm_na_range_t r(uint64_t s, uint64_t e, int64_t id, int prio, int len)
{
	mm_na_range_t x;
	x.start = s; x.end = e;
	x.key.id = id; x.key.priority = prio;
	x.key.match_len = len; x.key.match_type = MM_NA_RANGE;
	return x;
}

int main(void)
{
	mm_na_key_t out;

	/* --- non-overlapping ranges stay independent --- */
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(100, 200, 1, 0, 1);
		in[1] = r(300, 400, 2, 0, 1);
		f = mm_na_ranges_build(in, 2);
		assert(f);
		assert(mm_na_ranges_lookup(f, 150, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 350, &out) == 1 && out.id == 2);
		assert(mm_na_ranges_lookup(f, 250, &out) == 0);   /* the gap */
		assert(mm_na_ranges_lookup(f,  99, &out) == 0);
		assert(mm_na_ranges_lookup(f, 401, &out) == 0);
		/* Inclusive bounds. */
		assert(mm_na_ranges_lookup(f, 100, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 200, &out) == 1 && out.id == 1);
		mm_na_ranges_free(f);
	}

	/* --- partial overlap splits into three segments --- */
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(100, 200, 1,  0, 1);
		in[1] = r(150, 250, 2, 10, 1);   /* higher priority */
		f = mm_na_ranges_build(in, 2);
		assert(mm_na_ranges_lookup(f, 120, &out) == 1 && out.id == 1);  /* only #1 */
		assert(mm_na_ranges_lookup(f, 175, &out) == 1 && out.id == 2);  /* both, #2 wins */
		assert(mm_na_ranges_lookup(f, 220, &out) == 1 && out.id == 2);  /* only #2 */
		/* The boundary digits themselves. */
		assert(mm_na_ranges_lookup(f, 149, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 150, &out) == 1 && out.id == 2);
		assert(mm_na_ranges_lookup(f, 200, &out) == 1 && out.id == 2);
		assert(mm_na_ranges_lookup(f, 201, &out) == 1 && out.id == 2);
		mm_na_ranges_free(f);
	}

	/* --- a high-priority range fully contained in a low-priority one --- */
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(1000, 9999, 1,  0, 1);
		in[1] = r(5000, 5099, 2, 50, 1);
		f = mm_na_ranges_build(in, 2);
		assert(mm_na_ranges_lookup(f, 4999, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 5050, &out) == 1 && out.id == 2);
		assert(mm_na_ranges_lookup(f, 5100, &out) == 1 && out.id == 1);
		mm_na_ranges_free(f);
	}

	/* --- equal priority: longer match_len wins, then lower id --- */
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(100, 200, 1, 0, 4);
		in[1] = r(100, 200, 2, 0, 8);    /* tighter common prefix */
		f = mm_na_ranges_build(in, 2);
		assert(mm_na_ranges_lookup(f, 150, &out) == 1 && out.id == 2);
		mm_na_ranges_free(f);
	}
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(100, 200, 9, 0, 4);
		in[1] = r(100, 200, 3, 0, 4);    /* identical but lower id */
		f = mm_na_ranges_build(in, 2);
		assert(mm_na_ranges_lookup(f, 150, &out) == 1 && out.id == 3);
		mm_na_ranges_free(f);
	}

	/* --- degenerate inputs --- */
	{
		mm_na_ranges_t *f = mm_na_ranges_build(NULL, 0);
		assert(f);
		assert(mm_na_ranges_lookup(f, 42, &out) == 0);
		mm_na_ranges_free(f);
	}
	{
		mm_na_range_t in[1];
		mm_na_ranges_t *f;
		in[0] = r(777, 777, 1, 0, 3);     /* single-value range */
		f = mm_na_ranges_build(in, 1);
		assert(mm_na_ranges_lookup(f, 777, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 776, &out) == 0);
		assert(mm_na_ranges_lookup(f, 778, &out) == 0);
		mm_na_ranges_free(f);
	}

	/* --- an inverted range is dropped, not honoured --- */
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(500, 100, 1, 0, 1);     /* start > end */
		in[1] = r(600, 700, 2, 0, 1);
		f = mm_na_ranges_build(in, 2);
		assert(mm_na_ranges_lookup(f, 300, &out) == 0);
		assert(mm_na_ranges_lookup(f, 650, &out) == 1 && out.id == 2);
		mm_na_ranges_free(f);
	}

	/* --- a range ending at UINT64_MAX covers its whole span --- */
	{
		mm_na_range_t in[1];
		mm_na_ranges_t *f;
		in[0] = r(5, UINT64_MAX, 1, 0, 1);
		f = mm_na_ranges_build(in, 1);
		assert(mm_na_ranges_lookup(f, 5, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 6, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, UINT64_MAX, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 4, &out) == 0);
		mm_na_ranges_free(f);
	}

	/* --- an open-ended range coexisting with a higher-priority island --- */
	{
		mm_na_range_t in[2];
		mm_na_ranges_t *f;
		in[0] = r(5, UINT64_MAX, 1,  0, 1);
		in[1] = r(100, 200,      2, 50, 1);
		f = mm_na_ranges_build(in, 2);
		assert(mm_na_ranges_lookup(f, 50,  &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, 150, &out) == 1 && out.id == 2);
		assert(mm_na_ranges_lookup(f, 201, &out) == 1 && out.id == 1);
		assert(mm_na_ranges_lookup(f, UINT64_MAX, &out) == 1 && out.id == 1);
		mm_na_ranges_free(f);
	}

	printf("test_na_ranges: all assertions passed\n");
	return 0;
}
