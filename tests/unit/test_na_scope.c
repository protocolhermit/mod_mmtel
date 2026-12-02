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
#include <stdio.h>
#include <string.h>
#include "../../src/mm_na_scope.h"

int main(void)
{
	mm_na_scope_set_t s;

	/* A fresh set is empty and is not a full rebuild. */
	mm_na_scope_reset(&s);
	assert(mm_na_scope_is_full(&s) == 0);
	assert(mm_na_scope_count(&s) == 0);
	assert(mm_na_scope_high(&s) == 0);

	/* dnset scopes accumulate by name and deduplicate. */
	mm_na_scope_add(&s, "dnset", "delhi", 10);
	mm_na_scope_add(&s, "dnset", "mumbai", 11);
	mm_na_scope_add(&s, "dnset", "delhi", 12);
	assert(mm_na_scope_is_full(&s) == 0);
	assert(mm_na_scope_count(&s) == 2);
	assert(!strcmp(mm_na_scope_name(&s, 0), "delhi"));
	assert(!strcmp(mm_na_scope_name(&s, 1), "mumbai"));

	/* high_revision is the maximum seen, not the last seen: change_log rows
	 * arrive ordered today, but the watermark must not depend on that. */
	assert(mm_na_scope_high(&s) == 12);
	mm_na_scope_add(&s, "dnset", "delhi", 5);
	assert(mm_na_scope_high(&s) == 12);

	/* Any scope other than a named dnset promotes to a full rebuild, and
	 * promotion is sticky. */
	mm_na_scope_add(&s, "plan", "local", 13);
	assert(mm_na_scope_is_full(&s) == 1);
	assert(mm_na_scope_high(&s) == 13);
	mm_na_scope_add(&s, "dnset", "delhi", 14);
	assert(mm_na_scope_is_full(&s) == 1);
	assert(mm_na_scope_high(&s) == 14);

	{
		mm_na_scope_set_t t;
		mm_na_scope_reset(&t);
		mm_na_scope_add(&t, "location", NULL, 1);
		assert(mm_na_scope_is_full(&t) == 1);
	}
	{
		mm_na_scope_set_t t;
		mm_na_scope_reset(&t);
		mm_na_scope_add(&t, "all", NULL, 1);
		assert(mm_na_scope_is_full(&t) == 1);
	}
	/* A dnset row with no name says "something in some dn-set changed" and
	 * cannot be narrowed, so it is a full rebuild too. */
	{
		mm_na_scope_set_t t;
		mm_na_scope_reset(&t);
		mm_na_scope_add(&t, "dnset", "", 1);
		assert(mm_na_scope_is_full(&t) == 1);
	}
	/* An unknown scope string from a future provisioning system must fail
	 * safe -- rebuild everything rather than silently ignore the change. */
	{
		mm_na_scope_set_t t;
		mm_na_scope_reset(&t);
		mm_na_scope_add(&t, "tariff", "x", 1);
		assert(mm_na_scope_is_full(&t) == 1);
	}

	/* Past MM_NA_SCOPE_MAX distinct dn-sets, tracking more names is worse than
	 * rebuilding the lot. */
	{
		mm_na_scope_set_t t;
		int i;
		char name[16];
		mm_na_scope_reset(&t);
		for (i = 0; i < MM_NA_SCOPE_MAX; i++) {
			sprintf(name, "set%d", i);
			mm_na_scope_add(&t, "dnset", name, i + 1);
		}
		assert(mm_na_scope_is_full(&t) == 0);
		assert(mm_na_scope_count(&t) == MM_NA_SCOPE_MAX);
		mm_na_scope_add(&t, "dnset", "one-too-many", 999);
		assert(mm_na_scope_is_full(&t) == 1);
		assert(mm_na_scope_high(&t) == 999);
	}

	/* A name longer than the schema's VARCHAR(64) cannot be a real dn-set, so
	 * it must not be silently truncated into a match against a different set. */
	{
		mm_na_scope_set_t t;
		char big[MM_NA_SCOPE_KEYLEN + 8];
		memset(big, 'a', sizeof(big) - 1);
		big[sizeof(big) - 1] = '\0';
		mm_na_scope_reset(&t);
		mm_na_scope_add(&t, "dnset", big, 1);
		assert(mm_na_scope_is_full(&t) == 1);
	}

	printf("test_na_scope: all assertions passed\n");
	return 0;
}
