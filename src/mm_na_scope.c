#include "mm_na_scope.h"
#include <string.h>

void mm_na_scope_reset(mm_na_scope_set_t *s)
{
	memset(s, 0, sizeof(*s));
}

void mm_na_scope_add(mm_na_scope_set_t *s, const char *scope, const char *key,
                     int64_t revision)
{
	int i;

	if (revision > s->high) s->high = revision;
	if (s->full) return;

	if (!scope || strcmp(scope, "dnset") != 0) { s->full = 1; return; }
	if (!key || !key[0])                       { s->full = 1; return; }
	if (strlen(key) >= MM_NA_SCOPE_KEYLEN)     { s->full = 1; return; }

	for (i = 0; i < s->count; i++)
		if (!strcmp(s->keys[i], key)) return;      /* already dirty */

	if (s->count >= MM_NA_SCOPE_MAX) { s->full = 1; return; }

	memcpy(s->keys[s->count], key, strlen(key) + 1);
	s->count++;
}

int mm_na_scope_is_full(const mm_na_scope_set_t *s) { return s->full; }
int mm_na_scope_count(const mm_na_scope_set_t *s)   { return s->full ? 0 : s->count; }

const char *mm_na_scope_name(const mm_na_scope_set_t *s, int i)
{
	if (i < 0 || i >= s->count) return "";
	return s->keys[i];
}

int64_t mm_na_scope_high(const mm_na_scope_set_t *s) { return s->high; }
