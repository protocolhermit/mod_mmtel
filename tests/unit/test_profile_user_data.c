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

/* mm_profile_user_data: Cx name first, Sh code-702 name as fallback.
 * switch_channel_get_variable is stubbed; mm_profile.c's other FreeSWITCH/redis
 * symbols are left unresolved (never called here). */
#include "../../src/mm_profile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *cx, *sh;

const char *switch_channel_get_variable_dup(switch_channel_t *c, const char *n, switch_bool_t d, int idx);
const char *switch_channel_get_variable_dup(switch_channel_t *c, const char *n, switch_bool_t d, int idx)
{
	(void)c; (void)d; (void)idx;
	if (!strcmp(n, "diameter_avp_User-Data")) return cx;
	if (!strcmp(n, "diameter_avp_User-Data-29.329")) return sh;
	return NULL;
}

int main(void)
{
	cx = "cx"; sh = "sh";
	assert(!strcmp(mm_profile_user_data(NULL), "cx"));   /* Cx name wins */
	cx = NULL;
	assert(!strcmp(mm_profile_user_data(NULL), "sh"));   /* fallback to 29.329 */
	cx = "";
	assert(!strcmp(mm_profile_user_data(NULL), "sh"));   /* empty counts as unset */
	sh = NULL;
	assert(mm_profile_user_data(NULL) == NULL);
	printf("test_profile_user_data: all assertions passed\n");
	return 0;
}
