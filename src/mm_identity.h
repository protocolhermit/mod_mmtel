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

#ifndef MM_IDENTITY_H
#define MM_IDENTITY_H
#include <stddef.h>

/* Wrap a raw identity (bare user, user@host, or an already-schemed sip:/sips:/tel: URI)
 * into a URI. domain is appended only when raw is a bare user with no scheme and no '@'.
 * No FreeSWITCH dependency — pure string logic. */
void mm_wrap_identity_uri(const char *raw, const char *domain, char *out, size_t outlen);

/* Format the ATIS/3GPP outbound R-URI splice: <dialled-DN>;rn=<rn>;npdi.
 * No FreeSWITCH dependency — pure string logic. */
void mm_resolve_splice_ruri(const char *dialed_dn, const char *rn, char *out, size_t outlen);

/* Canonicalize an already-stripped-and-lowercased "sip:"/"sips:"/"tel:" (or bare) identity
 * by E.164-normalizing its user-part when that user-part is tel-number-shaped (digits/+/
 * formatting punctuation, no letters): strips punctuation, keeps a leading '+' (or promotes
 * a leading "00" to one). A username-based identity (e.g. "sip:alice@domain") passes through
 * byte-for-byte, as does a bare-digit "sip:" user-part with no '+' or punctuation (it may be a
 * numeric username), and any number over 63 digits (never truncated) -- there are no digits to normalize and rewriting it would corrupt the IMPU.
 * Used by mod_mmtel's mm_profile_canonicalize_impu so two captures of the same subscriber's
 * C-MSISDN (differing only in spacing/dashes/"00" vs "+") hash to the same anchor-table key.
 * No FreeSWITCH dependency — pure string logic. */
void mm_identity_e164_normalize(const char *in, char *out, size_t outlen);

#endif
