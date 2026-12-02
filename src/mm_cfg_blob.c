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

#include "mm_cfg_blob.h"
#include <stdio.h>
#include <string.h>

/* A value carrying a separator would shift every field after it on read. */
static int clean(const char *s)
{
	return s && !strchr(s, '\t') && !strchr(s, '\n');
}

/* snprintf returns what it *would* have written, so >= outlen means truncated. */
static int wrote(int n, size_t outlen)
{
	return (n < 0 || (size_t)n >= outlen) ? -1 : n;
}

int mm_cfg_blob_put_revision(char *out, size_t outlen, long long revision)
{
	return wrote(snprintf(out, outlen, "R\t%lld\n", revision), outlen);
}

int mm_cfg_blob_put_section(char *out, size_t outlen, const char *section, int enabled)
{
	if (!clean(section)) return -1;
	return wrote(snprintf(out, outlen, "S\t%s\t%d\n", section, enabled ? 1 : 0), outlen);
}

int mm_cfg_blob_put_param(char *out, size_t outlen, const char *section,
                          const char *name, const char *value)
{
	if (!clean(section) || !clean(name) || !clean(value)) return -1;
	return wrote(snprintf(out, outlen, "P\t%s\t%s\t%s\n", section, name, value), outlen);
}

int mm_cfg_blob_put_list(char *out, size_t outlen, int list_id, int seq,
                         const char *cols[], int ncols)
{
	char body[1152] = "";
	size_t used = 0;
	int i, n;

	for (i = 0; i < ncols; i++) {
		int w;
		if (!clean(cols[i])) return -1;
		w = snprintf(body + used, sizeof(body) - used, "\t%s", cols[i]);
		if (w < 0 || (size_t)w >= sizeof(body) - used) return -1;
		used += (size_t)w;
	}
	n = snprintf(out, outlen, "L\t%d\t%d%s\n", list_id, seq, body);
	return wrote(n, outlen);
}

/* Minimum field count per kind, including the kind itself. */
static int min_fields(char kind)
{
	switch (kind) {
	case 'R': return 2;
	case 'S': return 3;
	case 'P': return 4;
	case 'L': return 4;   /* kind, list-id, seq, at least one column */
	default:  return -1;
	}
}

int mm_cfg_blob_read(const char *in, mm_cfg_blob_sink_t sink, void *user)
{
	const char *p = in;

	if (!in) return 0;
	while (*p) {
		char f[MM_CFG_BLOB_MAXF][256];
		const char *eol = strchr(p, '\n');
		size_t linelen = eol ? (size_t)(eol - p) : strlen(p);
		size_t off = 0;
		int nf = 0, need;
		char kind;

		if (linelen == 0) { p = eol ? eol + 1 : p + linelen; continue; }

		kind = p[0];
		if ((need = min_fields(kind)) < 0) return -1;

		/* Split on tabs. The kind is field 0 and is dropped, so the sink sees
		 * only the payload -- that keeps the test's indices readable. */
		while (off < linelen && nf < MM_CFG_BLOB_MAXF) {
			const char *start = p + off;
			const char *tab = memchr(start, '\t', linelen - off);
			size_t flen = tab ? (size_t)(tab - start) : linelen - off;
			if (flen > 255) flen = 255;
			memcpy(f[nf], start, flen);
			f[nf][flen] = '\0';
			nf++;
			if (!tab) break;
			off = (size_t)(tab - p) + 1;
		}

		if (nf < need) return -1;

		/* Shift the kind out: the sink is given the payload fields only. */
		{
			char payload[MM_CFG_BLOB_MAXF][256];
			int i;
			for (i = 1; i < nf; i++) memcpy(payload[i - 1], f[i], sizeof(f[i]));
			if (sink) sink(kind, nf - 1, payload, user);
		}

		p = eol ? eol + 1 : p + linelen;
	}
	return 0;
}
