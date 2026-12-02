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

/* Circuit-breaker state machine. Time is injected so the cooldown is tested
 * without sleeping -- a test that sleeps 30s never gets run. */
#include "../../src/mm_hook_breaker.h"
#include <assert.h>
#include <stdio.h>

static void test_closed_allows_by_default(void)
{
	mm_hook_breaker_t b;
	mm_hook_breaker_init(&b, 3, 30);
	assert(mm_hook_breaker_allow(&b, 1000));
	assert(b.state == MM_BRK_CLOSED);
	printf("ok closed_allows_by_default\n");
}

static void test_success_resets_consecutive_failures(void)
{
	mm_hook_breaker_t b;
	mm_hook_breaker_init(&b, 3, 30);
	mm_hook_breaker_record(&b, 0, 1000);
	mm_hook_breaker_record(&b, 0, 1001);
	mm_hook_breaker_record(&b, 1, 1002);   /* success clears the streak */
	mm_hook_breaker_record(&b, 0, 1003);
	mm_hook_breaker_record(&b, 0, 1004);
	assert(b.state == MM_BRK_CLOSED);      /* only 2 consecutive */
	assert(mm_hook_breaker_allow(&b, 1005));
	printf("ok success_resets_consecutive_failures\n");
}

static void test_trips_at_threshold(void)
{
	mm_hook_breaker_t b;
	mm_hook_breaker_init(&b, 3, 30);
	mm_hook_breaker_record(&b, 0, 1000);
	mm_hook_breaker_record(&b, 0, 1001);
	assert(b.state == MM_BRK_CLOSED);
	mm_hook_breaker_record(&b, 0, 1002);   /* third consecutive */
	assert(b.state == MM_BRK_OPEN);
	assert(!mm_hook_breaker_allow(&b, 1003));
	assert(b.trips == 1);
	printf("ok trips_at_threshold\n");
}

static void test_cooldown_admits_one_probe(void)
{
	mm_hook_breaker_t b;
	mm_hook_breaker_init(&b, 2, 30);
	mm_hook_breaker_record(&b, 0, 1000);
	mm_hook_breaker_record(&b, 0, 1000);
	assert(b.state == MM_BRK_OPEN);

	assert(!mm_hook_breaker_allow(&b, 1029));  /* still cooling */
	assert(mm_hook_breaker_allow(&b, 1030));   /* probe admitted */
	assert(b.state == MM_BRK_HALF_OPEN);
	assert(!mm_hook_breaker_allow(&b, 1030));  /* only one at a time */
	printf("ok cooldown_admits_one_probe\n");
}

static void test_probe_success_closes(void)
{
	mm_hook_breaker_t b;
	mm_hook_breaker_init(&b, 2, 30);
	mm_hook_breaker_record(&b, 0, 1000);
	mm_hook_breaker_record(&b, 0, 1000);
	assert(mm_hook_breaker_allow(&b, 1030));
	mm_hook_breaker_record(&b, 1, 1030);
	assert(b.state == MM_BRK_CLOSED);
	assert(mm_hook_breaker_allow(&b, 1031));
	printf("ok probe_success_closes\n");
}

static void test_probe_failure_restarts_cooldown(void)
{
	mm_hook_breaker_t b;
	mm_hook_breaker_init(&b, 2, 30);
	mm_hook_breaker_record(&b, 0, 1000);
	mm_hook_breaker_record(&b, 0, 1000);
	assert(mm_hook_breaker_allow(&b, 1030));
	mm_hook_breaker_record(&b, 0, 1030);       /* probe failed */
	assert(b.state == MM_BRK_OPEN);
	assert(!mm_hook_breaker_allow(&b, 1059));  /* new cooldown from 1030 */
	assert(mm_hook_breaker_allow(&b, 1060));
	printf("ok probe_failure_restarts_cooldown\n");
}

/* threshold 0 disables the breaker entirely -- an operator opt-out. */
static void test_zero_threshold_never_trips(void)
{
	mm_hook_breaker_t b;
	int i;
	mm_hook_breaker_init(&b, 0, 30);
	for (i = 0; i < 100; i++) mm_hook_breaker_record(&b, 0, 1000 + i);
	assert(b.state == MM_BRK_CLOSED);
	assert(mm_hook_breaker_allow(&b, 2000));
	printf("ok zero_threshold_never_trips\n");
}

int main(void)
{
	test_closed_allows_by_default();
	test_success_resets_consecutive_failures();
	test_trips_at_threshold();
	test_cooldown_admits_one_probe();
	test_probe_success_closes();
	test_probe_failure_restarts_cooldown();
	test_zero_threshold_never_trips();
	printf("ALL PASS\n");
	return 0;
}
