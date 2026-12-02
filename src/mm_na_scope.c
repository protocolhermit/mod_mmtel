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
