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

#include "mm_hook_breaker.h"
#include <string.h>

void mm_hook_breaker_init(mm_hook_breaker_t *b, int threshold, int cooldown_secs)
{
	memset(b, 0, sizeof(*b));
	b->state         = MM_BRK_CLOSED;
	b->threshold     = threshold;
	b->cooldown_secs = cooldown_secs > 0 ? cooldown_secs : 30;
}

int mm_hook_breaker_allow(mm_hook_breaker_t *b, long now)
{
	switch (b->state) {
	case MM_BRK_CLOSED:
		return 1;
	case MM_BRK_OPEN:
		if (now - b->opened_at >= b->cooldown_secs) {
			b->state = MM_BRK_HALF_OPEN;   /* admit exactly one probe */
			return 1;
		}
		return 0;
	case MM_BRK_HALF_OPEN:
		return 0;                          /* a probe is already in flight */
	}
	return 1;
}

void mm_hook_breaker_record(mm_hook_breaker_t *b, int success, long now)
{
	if (success) {
		b->consecutive = 0;
		b->state = MM_BRK_CLOSED;
		return;
	}
	b->consecutive++;
	if (b->state == MM_BRK_HALF_OPEN) {
		/* Probe failed: reopen and restart the cooldown from now, so a dead
		 * handler is retried at a fixed cadence rather than every call. */
		b->state = MM_BRK_OPEN;
		b->opened_at = now;
		return;
	}
	if (b->threshold > 0 && b->consecutive >= b->threshold &&
	    b->state == MM_BRK_CLOSED) {
		b->state = MM_BRK_OPEN;
		b->opened_at = now;
		b->trips++;
	}
}

const char *mm_hook_breaker_state_name(mm_brk_state_t s)
{
	switch (s) {
	case MM_BRK_CLOSED:    return "closed";
	case MM_BRK_OPEN:      return "open";
	case MM_BRK_HALF_OPEN: return "half-open";
	}
	return "unknown";
}
