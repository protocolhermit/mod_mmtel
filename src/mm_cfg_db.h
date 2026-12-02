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

#ifndef MM_CFG_DB_H
#define MM_CFG_DB_H
#include <switch.h>

/* A flat, pool-allocated snapshot of the config schema. It holds no
 * interpretation: this is the database equivalent of a parsed switch_xml_t
 * tree, and mm_config.c does the interpreting. */

typedef struct { char section[32]; char name[64]; char value[256]; } mm_cfg_row_param_t;
typedef struct { char section[32]; int  enabled; }                   mm_cfg_row_section_t;

/* One row shape covers every list table. They differ only in how many text
 * columns they use and what those columns mean, so a single shape avoids ten
 * near-identical callbacks. Column meanings are documented per table in
 * mm_cfg_db.c beside the SELECT that fills them. */
#define MM_CFG_LIST_COLS 4
typedef struct { int seq; char col[MM_CFG_LIST_COLS][256]; } mm_cfg_row_list_t;

typedef enum {
	MM_CFG_LIST_EMERG_NUMBER = 0,
	MM_CFG_LIST_PRIORITY_NS,
	MM_CFG_LIST_ROAMING_VISITED,
	MM_CFG_LIST_LI_ENDPOINT,
	MM_CFG_LIST_ANNOUNCEMENT,
	MM_CFG_LIST_WILDCARD,
	MM_CFG_LIST_LNP_MAP,
	MM_CFG_LIST_ENUM_MAP,
	MM_CFG_LIST_STIR_CERT,
	MM_CFG_LIST_IMSSF_TRIGGER,
	MM_CFG_LIST_HOOK,
	MM_CFG_LIST_MAX
} mm_cfg_list_id_t;

typedef struct mm_cfg_rows {
	mm_cfg_row_param_t   *params;   uint32_t param_count;
	mm_cfg_row_section_t *sections; uint32_t section_count;
	mm_cfg_row_list_t    *lists[MM_CFG_LIST_MAX];
	uint32_t              list_count[MM_CFG_LIST_MAX];
	int64_t               revision;
} mm_cfg_rows_t;

switch_status_t mm_cfg_db_revision(const char *dsn, int64_t *out,
                                   char *errbuf, size_t errlen);
switch_status_t mm_cfg_db_load(const char *dsn, switch_memory_pool_t *pool,
                               mm_cfg_rows_t *out, char *errbuf, size_t errlen);

/* Scalar accessors. Each returns dflt when the row is absent, so callers read
 * as a single declaration of intent rather than default-then-override. */
const char *mm_cfg_str (const mm_cfg_rows_t *r, const char *section,
                        const char *name, const char *dflt);
int         mm_cfg_int (const mm_cfg_rows_t *r, const char *section,
                        const char *name, int dflt);
int         mm_cfg_bool(const mm_cfg_rows_t *r, const char *section,
                        const char *name, int dflt);
/* 1 when the section row says enabled. A missing row means the section was
 * never provisioned, which is the same as omitting the XML element. */
int         mm_cfg_section_on(const mm_cfg_rows_t *r, const char *section);

/* Fail the generation when a list overruns its fixed array. The XML path
 * truncates silently; dropping a lawful-intercept endpoint without a word is
 * the kind of thing found during an audit. */
switch_status_t mm_cfg_list_cap(const mm_cfg_rows_t *r, mm_cfg_list_id_t id,
                                uint32_t cap, char *errbuf, size_t errlen);

#endif
