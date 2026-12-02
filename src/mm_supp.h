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

#ifndef MM_SUPP_H
#define MM_SUPP_H
#include <switch.h>
#include "mm_config.h"

/* CONF (TS 24.605): does this Request-URI match the configured conference-factory pattern? */
int mm_supp_is_conf(mm_cfg_gen_t *gen, const char *req_uri);

/* CONF: route the leg into a mod_conference room (local mode) or MRFP (later).
 * The room is named by the factory URI user-part so all callers to the same
 * factory URI join one ad-hoc room. Anchors media (drops bypass). */
switch_status_t mm_supp_conf_route(switch_core_session_t *session, mm_cfg_gen_t *gen,
								   const char *callee_raw);

/* MWI (TS 24.606): fire a MESSAGE_WAITING event -> mod_sofia emits the out-of-dialog NOTIFY
 * (application/simple-message-summary) toward the served-user IMPU. Returns FALSE if impu is
 * empty. waiting is "yes"/"no" (switch_true parsed); vnew/vold default "0"; account defaults
 * to impu. */
switch_status_t mm_supp_mwi(const char *impu, const char *waiting, const char *vnew,
							const char *vold, const char *account);

#endif
