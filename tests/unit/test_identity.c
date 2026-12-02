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

/* Standalone unit test for mm_wrap_identity_uri: bare user, user@host, and already-schemed
 * sip:/sips:/tel: URIs must all come out correctly -- in particular a bare tel: URI (no '@',
 * no angle brackets) must NOT get double-wrapped as "sip:tel:...". */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../src/mm_identity.h"

int main(void)
{
	char out[256];

	mm_wrap_identity_uri("1234", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:1234@ims.test"));

	mm_wrap_identity_uri("+911140445001", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:+911140445001@ims.test"));

	mm_wrap_identity_uri("tel:+911140445001", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "tel:+911140445001"));

	mm_wrap_identity_uri("TEL:+911140445001", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "TEL:+911140445001"));

	mm_wrap_identity_uri("1234@otherhost", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:1234@otherhost"));

	mm_wrap_identity_uri("sip:1234@otherhost", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:1234@otherhost"));

	mm_wrap_identity_uri("sips:1234@otherhost", "ims.test", out, sizeof(out));
	assert(!strcmp(out, "sips:1234@otherhost"));

	mm_resolve_splice_ruri("+919876543210", "+911150042042", out, sizeof(out));
	assert(!strcmp(out, "+919876543210;rn=+911150042042;npdi"));

	mm_resolve_splice_ruri("09876543210", "+911150042042", out, sizeof(out));
	assert(!strcmp(out, "09876543210;rn=+911150042042;npdi"));

	mm_identity_e164_normalize("sip:+91 11-4044-5001@ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:+911140445001@ims.test"));

	mm_identity_e164_normalize("sip:0091 11 4044 5001@ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:+911140445001@ims.test"));

	mm_identity_e164_normalize("tel:+91 11 4044 5001", out, sizeof(out));
	assert(!strcmp(out, "tel:+911140445001"));

	mm_identity_e164_normalize("sip:alice@ims.mnc001.mcc001.3gppnetwork.org", out, sizeof(out));
	assert(!strcmp(out, "sip:alice@ims.mnc001.mcc001.3gppnetwork.org"));

	mm_identity_e164_normalize("911140445001", out, sizeof(out));
	assert(!strcmp(out, "911140445001"));

	/* edge cases */
	mm_identity_e164_normalize("", out, sizeof(out));
	assert(!strcmp(out, ""));
	mm_identity_e164_normalize(NULL, out, sizeof(out));
	assert(!strcmp(out, ""));
	mm_identity_e164_normalize("sips:+91 11 4044 5001@ims.test", out, sizeof(out));
	assert(!strcmp(out, "sips:+911140445001@ims.test"));
	mm_identity_e164_normalize("tel:0091-11-4044-5001", out, sizeof(out));
	assert(!strcmp(out, "tel:+911140445001"));
	/* bare-digit sip username is not rewritten */
	mm_identity_e164_normalize("sip:0012345@ims.test", out, sizeof(out));
	assert(!strcmp(out, "sip:0012345@ims.test"));
	/* over-long digit string passes through, not truncated */
	{
		char in2[210];
		memset(in2, '7', 100); in2[100] = '\0';
		memmove(in2 + 5, in2, 101); memcpy(in2, "tel:+", 5);
		mm_identity_e164_normalize(in2, out, sizeof(out));
		assert(!strcmp(out, in2));
	}

	printf("test_identity: all assertions passed\n");
	return 0;
}
