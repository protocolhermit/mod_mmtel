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

#ifndef MM_NA_MATCH_H
#define MM_NA_MATCH_H
#include <stddef.h>
#include <stdint.h>

/* Pure number-matching primitives for DB-driven number analysis.
 * No FreeSWITCH dependency — comparison, trie and interval logic only,
 * so the unit tests compile this file standalone. */

/* na_dn_entry.match_type discriminators. */
#define MM_NA_EXACT   1
#define MM_NA_PREFIX  2
#define MM_NA_RANGE   3
#define MM_NA_REGEX   4

/* Trie alphabet: digits 0-9 plus '+' at index 10. */
#define MM_NA_SYMBOLS 11

/* Identity and ordering fields of one candidate DN entry. The payload
 * (metadata, rewrite template, dn-set) lives in the index layer and is
 * recovered via id; keeping this struct small keeps the trie compact. */
typedef struct {
	int64_t id;
	int     priority;
	int     match_len;
	int     match_type;
} mm_na_key_t;

/* Ordering: priority DESC, match_len DESC, id ASC.
 * a must not be NULL. b may be NULL, in which case a always wins.
 * Returns 1 if a should beat b. */
int mm_na_better(const mm_na_key_t *a, const mm_na_key_t *b);

/* match_len for a range: the number of common leading digits of start and end. */
int mm_na_range_match_len(const char *start, const char *end);

/* Map a character to its trie symbol index, or -1 if it is not a valid
 * number character. '+' is a real symbol, never stripped: clean_digits()
 * preserves a leading '+' only when the input had one, so "+91..." and
 * "91..." are genuinely different numbering contexts. */
int mm_na_symbol(char c);

/* Prefix trie over the 11-symbol alphabet.
 *
 * Deliberately uncompressed: at the expected population (10^3-10^4 prefixes)
 * an uncompressed trie costs roughly 7 MB, so path compression buys nothing
 * for a materially harder implementation. The three functions below are the
 * whole interface, so compression can be added later without touching callers.
 */
typedef struct mm_na_trie mm_na_trie_t;

mm_na_trie_t *mm_na_trie_new(void);

/* Insert prefix with its key. If an entry already terminates at this prefix,
 * the better key by mm_na_better() is kept, so insert order does not matter.
 * Returns 0 on success, -1 on empty prefix, invalid symbol, or allocation failure. */
int mm_na_trie_insert(mm_na_trie_t *t, const char *prefix, const mm_na_key_t *key);

/* Descend number, collecting the best key across every prefix that matches.
 * Cannot stop at the first (longest) hit: a shorter prefix may carry a higher
 * priority, which is exactly why this is a trie and not a length-indexed hash.
 * Returns 1 and fills *out when something matched, 0 otherwise. */
int mm_na_trie_lookup(const mm_na_trie_t *t, const char *number, mm_na_key_t *out);

void mm_na_trie_free(mm_na_trie_t *t);

/* One configured range, inclusive of both bounds. */
typedef struct {
	uint64_t    start;
	uint64_t    end;
	mm_na_key_t key;
} mm_na_range_t;

/* Flattened, disjoint, sorted segments. */
typedef struct mm_na_ranges mm_na_ranges_t;

/* Decompose possibly-overlapping ranges into disjoint segments, each carrying
 * the single winning key for that span. Ranges with start > end are dropped.
 * The input array is not modified and need not outlive the call.
 * Returns NULL only on allocation failure; n == 0 yields a valid empty set. */
mm_na_ranges_t *mm_na_ranges_build(const mm_na_range_t *in, uint32_t n);

/* Binary search for the segment containing v. Returns 1 and fills *out, or 0. */
int mm_na_ranges_lookup(const mm_na_ranges_t *r, uint64_t v, mm_na_key_t *out);

void mm_na_ranges_free(mm_na_ranges_t *r);

/* Validate that every plan's fallback chain terminates.
 * fallback[i] is the index of plan i's fallback plan, or -1 for none; any
 * value outside [0, n) is treated as a broken chain and reported as failure.
 *
 * Returns 0 if every chain terminates, -1 on the first plan whose chain does
 * not. When bad_plan is non-NULL it receives that plan's index.
 *
 * This runs at index-build time so a provisioning typo is rejected before it
 * can hang a session thread. */
int mm_na_plan_check_cycles(const int *fallback, int n, int *bad_plan);

#endif
