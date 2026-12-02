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

/* Standalone unit test for mm_pcv_format (P-Charging-Vector orig-ioi construction).
 * Case 2 scope: legs mod_mmtel itself originates (CFU/CFB/CFNR(c)/hook-forward/ENUM-forward
 * via mm_services_route, CCBS recall, ECT retarget) must stamp orig-ioi with this network's
 * own domain -- never a literal "mmtel" token -- and a fresh icid-value per leg since each
 * is a genuinely new SIP dialog. mm_pcv_orig_value (mm_charging.c) wraps this with a real
 * switch_uuid_str() call and isn't unit-tested here: it needs a live FreeSWITCH core (same
 * reason mm_charging.c itself is only exercised by the sandbox/SIPp integration suite, not
 * tests/unit). */
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "../../src/mm_pcv.h"

static const char *find_param(const char *pcv, const char *key, char *buf, size_t buflen)
{
	const char *p = strstr(pcv, key);
	const char *end;
	if (!p) return NULL;
	p += strlen(key);
	end = strchr(p, ';');
	snprintf(buf, buflen, "%.*s", (int)(end ? (size_t)(end - p) : strlen(p)), p);
	return buf;
}

int main(void)
{
	char pcv[256], buf[128];

	mm_pcv_format("abc-123", "ims.operator-a.example", pcv, sizeof(pcv));

	/* orig-ioi must be the network's own domain, never a literal "mmtel" token. */
	assert(find_param(pcv, "orig-ioi=", buf, sizeof(buf)) != NULL);
	assert(!strcmp(buf, "ims.operator-a.example"));
	assert(strcasecmp(buf, "mmtel") != 0);

	/* icid-value carries through unchanged. */
	assert(find_param(pcv, "icid-value=", buf, sizeof(buf)) != NULL);
	assert(!strcmp(buf, "abc-123"));

	/* orig-ioi tracks whatever domain this network is configured with -- not hardcoded. */
	mm_pcv_format("def-456", "ims.operator-b.example", pcv, sizeof(pcv));
	assert(find_param(pcv, "orig-ioi=", buf, sizeof(buf)) != NULL);
	assert(!strcmp(buf, "ims.operator-b.example"));

	/* Distinct icid per leg (e.g. CCBS's a-leg vs b-leg) must not collide. */
	{
		char pcv_a[256], pcv_b[256];
		mm_pcv_format("leg-a-icid", "ims.test", pcv_a, sizeof(pcv_a));
		mm_pcv_format("leg-b-icid", "ims.test", pcv_b, sizeof(pcv_b));
		assert(strcmp(pcv_a, pcv_b) != 0);
	}

	/* Truncation safety: a too-small buffer must not overflow (snprintf semantics). */
	{
		char tiny[8];
		mm_pcv_format("abc-123", "ims.operator-a.example", tiny, sizeof(tiny));
		assert(strlen(tiny) == sizeof(tiny) - 1);
	}

	printf("test_pcv: all assertions passed\n");
	return 0;
}
