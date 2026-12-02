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

#include "mm_identity.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* Must check for an existing tel: scheme before falling back to "no '@' means bare user":
 * a tel: URI legitimately has no '@', and PAI/Request-URI on PSTN-interworked calls commonly
 * arrive as bare tel: (no angle brackets). Getting this wrong double-wraps it as
 * "sip:tel:+1234@domain". */
void mm_wrap_identity_uri(const char *raw, const char *domain, char *out, size_t outlen)
{
	if (!strncasecmp(raw, "sip:", 4) || !strncasecmp(raw, "sips:", 5) || !strncasecmp(raw, "tel:", 4))
		snprintf(out, outlen, "%s", raw);
	else if (strchr(raw, '@'))
		snprintf(out, outlen, "sip:%s", raw);
	else
		snprintf(out, outlen, "sip:%s@%s", raw, domain);
}

void mm_resolve_splice_ruri(const char *dialed_dn, const char *rn, char *out, size_t outlen)
{
	snprintf(out, outlen, "%s;rn=%s;npdi", dialed_dn, rn);
}

static void e164_digits(const char *raw, char *out, size_t len)
{
	const char *p = raw ? raw : "";
	char digits[64];
	size_t dn = 0;
	int plus = 0;

	if (len == 0) return;
	if (*p == '+') { plus = 1; p++; }
	for (; *p; p++) {
		if (!isdigit((unsigned char)*p)) continue;
		if (dn == sizeof(digits) - 1) {   /* not a phone number: never truncate, pass through */
			snprintf(out, len, "%s", raw);
			return;
		}
		digits[dn++] = (char)*p;
	}
	digits[dn] = '\0';

	if (dn == 0) { snprintf(out, len, "%s", raw ? raw : ""); return; }

	if (!plus && dn > 2 && digits[0] == '0' && digits[1] == '0') {
		plus = 1;
		memmove(digits, digits + 2, dn - 2 + 1);
	}
	snprintf(out, len, "%s%s", plus ? "+" : "", digits);
}

void mm_identity_e164_normalize(const char *in, char *out, size_t outlen)
{
	char buf[256], norm[256];
	char *p, *user, *rest = NULL;
	size_t schemelen = 0;
	int numeric, formatted;

	snprintf(buf, sizeof(buf), "%s", in ? in : "");

	if (!strncmp(buf, "sip:", 4)) schemelen = 4;
	else if (!strncmp(buf, "sips:", 5)) schemelen = 5;
	else if (!strncmp(buf, "tel:", 4)) schemelen = 4;
	user = buf + schemelen;
	if ((p = strchr(user, '@'))) { rest = p; *p = '\0'; }

	numeric = !!*user;
	formatted = (schemelen == 4 && buf[0] == 't') || *user == '+';   /* tel: or explicit '+' */
	for (p = user; numeric && *p; p++) {
		if (!isdigit((unsigned char)*p) && *p != '+' && *p != ' ' && *p != '-' &&
		    *p != '(' && *p != ')' && *p != '.')
			numeric = 0;
		else if (!isdigit((unsigned char)*p))
			formatted = 1;
	}
	/* A bare-digit sip: user ("sip:0012345@d") may be a username; only rewrite it when
	 * something marks it as a telephone number (tel:, '+', or formatting punctuation). */
	if (!formatted) numeric = 0;

	if (numeric) e164_digits(user, norm, sizeof(norm));   /* user still '@'-truncated here */
	if (rest) *rest = '@';
	if (numeric)
		snprintf(out, outlen, "%.*s%s%s", (int)schemelen, buf, norm, rest ? rest : "");
	else
		snprintf(out, outlen, "%s", buf);
}
