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
