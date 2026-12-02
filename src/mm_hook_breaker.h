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

#ifndef MM_HOOK_BREAKER_H
#define MM_HOOK_BREAKER_H

/* Consecutive-failure circuit breaker, one per hook point.
 *
 * Without this, a hung handler makes every call pay the full timeout. Time is
 * a parameter rather than read internally so the cooldown is testable without
 * sleeping. FreeSWITCH-free for the same reason as mm_hook_plan.c. */

typedef enum {
	MM_BRK_CLOSED = 0,   /* normal: requests flow */
	MM_BRK_OPEN,         /* tripped: skip the network entirely */
	MM_BRK_HALF_OPEN     /* one probe in flight */
} mm_brk_state_t;

typedef struct {
	mm_brk_state_t state;
	int      threshold;       /* consecutive failures to trip; 0 disables */
	int      cooldown_secs;
	int      consecutive;
	long     opened_at;       /* epoch seconds when we last opened */
	unsigned trips;           /* lifetime, for mmtel status */
} mm_hook_breaker_t;

void        mm_hook_breaker_init(mm_hook_breaker_t *b, int threshold, int cooldown_secs);
/* 1 = send the request. Transitions OPEN -> HALF_OPEN when the cooldown has
 * elapsed, admitting exactly one probe. */
int         mm_hook_breaker_allow(mm_hook_breaker_t *b, long now);
void        mm_hook_breaker_record(mm_hook_breaker_t *b, int success, long now);
const char *mm_hook_breaker_state_name(mm_brk_state_t s);

#endif
