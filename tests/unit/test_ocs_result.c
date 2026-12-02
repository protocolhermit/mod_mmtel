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

#include <assert.h>
#include "../../src/mm_ocs_result.h"

int main(void)
{
	assert(mm_ocs_classify(2001) == MM_OCS_GRANT);
	assert(mm_ocs_classify(4012) == MM_OCS_DENY);
	assert(mm_ocs_classify(4010) == MM_OCS_DENY);
	assert(mm_ocs_classify(5003) == MM_OCS_DENY);
	assert(mm_ocs_classify(4011) == MM_OCS_NA);
	assert(mm_ocs_classify(3002) == MM_OCS_FAIL);   /* unable to deliver: OCS unreachable */
	assert(mm_ocs_classify(3004) == MM_OCS_FAIL);
	assert(mm_ocs_classify(5012) == MM_OCS_FAIL);
	assert(mm_ocs_classify(0) == MM_OCS_FAIL);      /* no code in answer */
	return 0;
}
