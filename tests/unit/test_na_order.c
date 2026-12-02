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

/* Standalone unit test for the number-analysis ordering comparator.
 * Ordering is: priority DESC, match_len DESC, id ASC. */
#include <assert.h>
#include <stdio.h>
#include "../../src/mm_na_match.h"

static mm_na_key_t k(int64_t id, int prio, int len, int type)
{
	mm_na_key_t x;
	x.id = id; x.priority = prio; x.match_len = len; x.match_type = type;
	return x;
}

int main(void)
{
	mm_na_key_t lo_prio  = k(1, 0,  12, MM_NA_PREFIX);
	mm_na_key_t hi_prio  = k(2, 100, 3, MM_NA_PREFIX);
	mm_na_key_t long_pfx = k(3, 0,  12, MM_NA_PREFIX);
	mm_na_key_t short_pfx= k(4, 0,   4, MM_NA_PREFIX);
	mm_na_key_t exact    = k(5, 0,  13, MM_NA_EXACT);

	/* Anything beats nothing. */
	assert(mm_na_better(&lo_prio, NULL) == 1);

	/* Priority dominates length: a 3-digit prefix at priority 100 beats a
	 * 12-digit prefix at priority 0. This is the deliberate override. */
	assert(mm_na_better(&hi_prio, &lo_prio) == 1);
	assert(mm_na_better(&lo_prio, &hi_prio) == 0);

	/* Equal priority falls back to longest match. */
	assert(mm_na_better(&long_pfx, &short_pfx) == 1);
	assert(mm_na_better(&short_pfx, &long_pfx) == 0);

	/* An exact number carries full length, so it outranks any prefix
	 * of the same number at equal priority. */
	assert(mm_na_better(&exact, &long_pfx) == 1);

	/* Equal priority and length: lower id wins, so two nodes loading the
	 * same rows in different orders can never disagree. */
	{
		mm_na_key_t a = k(7, 5, 9, MM_NA_PREFIX);
		mm_na_key_t b = k(9, 5, 9, MM_NA_PREFIX);
		assert(mm_na_better(&a, &b) == 1);
		assert(mm_na_better(&b, &a) == 0);
	}

	/* Negative priorities are legal and order normally (deprioritised catch-alls). */
	{
		mm_na_key_t neg = k(10, -5, 20, MM_NA_PREFIX);
		assert(mm_na_better(&short_pfx, &neg) == 1);
	}

	/* range match_len = common leading digits of start/end. */
	assert(mm_na_range_match_len("911140445200", "911140445299") == 10);
	assert(mm_na_range_match_len("555", "555") == 3);
	assert(mm_na_range_match_len("100", "999") == 0);
	assert(mm_na_range_match_len("", "") == 0);

	/* Symbol mapping: digits 0-9, '+' is symbol 10, everything else invalid. */
	assert(mm_na_symbol('0') == 0);
	assert(mm_na_symbol('9') == 9);
	assert(mm_na_symbol('+') == 10);
	assert(mm_na_symbol('#') == -1);
	assert(mm_na_symbol('a') == -1);

	printf("test_na_order: all assertions passed\n");
	return 0;
}
