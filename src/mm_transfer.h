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

#ifndef MM_TRANSFER_H
#define MM_TRANSFER_H
#include <switch.h>

/* ECT (TS 24.629): handle the transferor's mid-dialog REFER (event bind, spike S0b:
 * SWITCH_EVENT_CUSTOM / sofia::transferor). Blind (Refer-To only) is implemented here;
 * attended (Refer-To with Replaces) is a Task 11 stub. Re-applies outgoing barring,
 * re-runs number analysis, drives the transfer via uuid_* and keeps the charging session. */
void mm_transfer_on_refer(switch_event_t *event);

#endif
