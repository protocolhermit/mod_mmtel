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

#ifndef MM_REG_H
#define MM_REG_H
#include <switch.h>
#include "mm_config.h"

#define MM_REG_MAX_CONTACTS 8

typedef struct {
	char contact[256];
	char gruu[256];
	long expires;      /* absolute epoch */
	char q[8];
	char call_id[128];
} mm_reg_contact_t;

typedef enum { MM_REG_UNKNOWN = 0, MM_REG_REGISTERED, MM_REG_UNREACHABLE } mm_reg_state_t;

/* Upsert one contact for impu; expires_rel<=0 removes that contact. associated is a
 * comma-separated IMPU list to mirror the whole contact set onto (implicit reg set);
 * may be NULL. default_expires is used when expires_rel is unset/negative-but-not-zero. */
void mm_reg_register(const char *impu, const char *contact, const char *gruu,
                     const char *q, const char *call_id, int expires_rel,
                     const char *associated, int default_expires);
void mm_reg_unregister(const char *impu, const char *contact);

/* Live (unexpired) contacts into out[]; returns count (0..max). */
int mm_reg_lookup(const char *impu, mm_reg_contact_t *out, int max);

/* UNKNOWN: no record / redis down -> caller treats as reachable (route as today).
 * REGISTERED: >=1 live contact. UNREACHABLE: record exists but 0 live contacts. */
mm_reg_state_t mm_reg_reachability(const char *impu);

/* Active-dialog counter. incr returns new value (-1 on redis error). */
long mm_reg_dialog_incr(const char *impu, int ttl_s);
long mm_reg_dialog_decr(const char *impu);
long mm_reg_dialog_count(const char *impu);

/* sofia::register / ::unregister / ::expire handler (Task 4). */
void mm_reg_on_register(switch_event_t *event);
/* CHANNEL_HANGUP_COMPLETE handler: decrement dialog count for variable_mmtel_dlg_impu. */
void mm_reg_on_hangup(switch_event_t *event);

void mm_reg_status(const char *impu, switch_stream_handle_t *stream);

#endif
