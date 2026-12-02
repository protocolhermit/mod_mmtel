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

/* Standalone unit test for the number-analysis prefix trie.
 * Covers longest-prefix-match, priority override of LPM, and the
 * '+'-is-a-real-symbol rule. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../src/mm_na_match.h"

static mm_na_key_t k(int64_t id, int prio, const char *pfx)
{
	mm_na_key_t x;
	x.id = id; x.priority = prio;
	x.match_len = (int)strlen(pfx); x.match_type = MM_NA_PREFIX;
	return x;
}

static void ins(mm_na_trie_t *t, int64_t id, int prio, const char *pfx)
{
	mm_na_key_t key = k(id, prio, pfx);
	assert(mm_na_trie_insert(t, pfx, &key) == 0);
}

int main(void)
{
	mm_na_key_t out;

	/* --- longest prefix wins at equal priority --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		assert(t);
		ins(t, 1, 0, "+9111");
		ins(t, 2, 0, "+91114044");

		assert(mm_na_trie_lookup(t, "+911140449999", &out) == 1);
		assert(out.id == 2);                     /* the longer prefix */

		/* A number matching only the shorter prefix gets the shorter one. */
		assert(mm_na_trie_lookup(t, "+911122334455", &out) == 1);
		assert(out.id == 1);

		/* No prefix matches at all. */
		assert(mm_na_trie_lookup(t, "+442012345678", &out) == 0);
		mm_na_trie_free(t);
	}

	/* --- priority overrides LPM: a shorter, higher-priority prefix wins --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		ins(t, 1, 0,   "+91114044");   /* longer, default priority */
		ins(t, 2, 100, "+91");         /* shorter, elevated priority */

		assert(mm_na_trie_lookup(t, "+911140449999", &out) == 1);
		assert(out.id == 2);
		assert(out.priority == 100);
		mm_na_trie_free(t);
	}

	/* --- '+' is a distinct symbol, not stripped --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		ins(t, 1, 0, "+91");    /* international form */
		ins(t, 2, 0, "91");     /* national form — a DIFFERENT prefix */

		assert(mm_na_trie_lookup(t, "+911140449999", &out) == 1);
		assert(out.id == 1);
		assert(mm_na_trie_lookup(t, "911140449999", &out) == 1);
		assert(out.id == 2);
		mm_na_trie_free(t);
	}

	/* --- bare short codes coexist with E.164 --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		ins(t, 1, 0, "116");
		assert(mm_na_trie_lookup(t, "11612", &out) == 1);
		assert(out.id == 1);
		mm_na_trie_free(t);
	}

	/* --- duplicate prefix keeps the better key regardless of insert order --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		ins(t, 5, 0,  "+9111");
		ins(t, 6, 50, "+9111");        /* better, inserted second */
		assert(mm_na_trie_lookup(t, "+91114044", &out) == 1);
		assert(out.id == 6);
		mm_na_trie_free(t);
	}
	{
		mm_na_trie_t *t = mm_na_trie_new();
		ins(t, 6, 50, "+9111");        /* better, inserted first */
		ins(t, 5, 0,  "+9111");
		assert(mm_na_trie_lookup(t, "+91114044", &out) == 1);
		assert(out.id == 6);
		mm_na_trie_free(t);
	}

	/* --- an invalid character stops the descent but keeps what was found --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		ins(t, 1, 0, "+9111");
		assert(mm_na_trie_lookup(t, "+9111*99", &out) == 1);
		assert(out.id == 1);
		mm_na_trie_free(t);
	}

	/* --- rejected inserts --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		mm_na_key_t key = k(1, 0, "x");
		assert(mm_na_trie_insert(t, "", &key) == -1);      /* empty prefix */
		assert(mm_na_trie_insert(t, "+91#1", &key) == -1); /* invalid symbol */
		assert(mm_na_trie_lookup(t, "+9111", &out) == 0);
		mm_na_trie_free(t);
	}

	/* --- deep trie forces at least one node-array growth --- */
	{
		mm_na_trie_t *t = mm_na_trie_new();
		char buf[64];
		int i;
		for (i = 0; i < 200; i++) {
			snprintf(buf, sizeof(buf), "+9111%04d", i);
			ins(t, 1000 + i, 0, buf);
		}
		/* 'x' is not a valid symbol: descent stops there, but the prefix
		 * matched before it must still be returned. */
		assert(mm_na_trie_lookup(t, "+91110042xxx", &out) == 1);
		assert(out.id == 1042);
		assert(out.match_type == MM_NA_PREFIX);
		assert(mm_na_trie_lookup(t, "+911100425555", &out) == 1);
		assert(out.id == 1042);
		mm_na_trie_free(t);
	}

	printf("test_na_trie: all assertions passed\n");
	return 0;
}
