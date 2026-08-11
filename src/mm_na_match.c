#include <assert.h>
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
