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

#ifndef MM_HOOK_JSON_H
#define MM_HOOK_JSON_H
#include <switch.h>
#include "mm_hook_plan.h"
#include "mm_config.h"

/* Builds the request body. Caller frees the returned string with
 * switch_safe_free(). Returns NULL only on allocation failure.
 * raw_xml may be NULL (ON_INVITE, where the Sh dip has not happened yet):
 * the user_data object is then omitted entirely rather than sent empty. */
char *mm_hook_json_build_request(switch_core_session_t *session,
                                 mm_hook_point_t point,
                                 const mm_hook_point_cfg_t *cfg,
                                 const char *node_id,
                                 const char *raw_xml,
                                 int response_code,
                                 const char *response_reason);

/* Parses a handler response into out. Returns MM_HOOK_OK only when the JSON
 * parsed AND mm_hook_plan_validate() accepted it -- validate-then-execute
 * (spec 4.2 rule 5) is enforced here so no caller can skip it. */
mm_hook_err_t mm_hook_json_parse_plan(const char *body, mm_hook_plan_t *out);

#endif
