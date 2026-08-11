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

#endif
