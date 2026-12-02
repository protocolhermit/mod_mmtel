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

#ifndef MM_PCV_H
#define MM_PCV_H
#include <stddef.h>

/* Build a P-Charging-Vector value (RFC 3455 / TS 24.229) for a leg mod_mmtel itself
 * originates: icid identifies this leg's own dialog (fresh per leg -- it's a new SIP
 * dialog, not a relayed one); domain is this network's own SIP domain (orig-ioi) --
 * never a literal "mmtel" token. Pure string construction, no FreeSWITCH dependency,
 * so it's unit-testable in isolation (see tests/unit/test_pcv.c). */
void mm_pcv_format(const char *icid, const char *domain, char *out, size_t len);

#endif
