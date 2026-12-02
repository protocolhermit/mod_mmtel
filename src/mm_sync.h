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

#ifndef MM_SYNC_H
#define MM_SYNC_H
#include <switch.h>

/* Background synchroniser for module configuration and number-analysis.
 *
 * One thread for the whole module. It owns no configuration: every cycle it
 * takes a reference on the current config generation, reads na_dsn and the
 * poll/debounce settings from it, and releases it. That is what keeps an
 * `mmtel reload` -- which replaces the whole generation including its
 * mm_analysis_t -- from leaving this thread holding a freed pointer.
 *
 * Each cycle runs the configuration phase first, then number-analysis: a
 * config reload can change na_dsn, which the number-analysis phase then
 * reads, so config must settle before it runs. */

switch_status_t mm_sync_start(switch_memory_pool_t *pool);
void mm_sync_stop(void);

/* Wake the thread. The debounce window starts on the first kick and is not
 * extended by later ones, so a provisioning storm costs one rebuild and
 * bounded latency rather than an unbounded delay. Safe from any thread. */
void mm_sync_kick(void);

/* Run one synchronisation cycle inline and report the outcome. Used by
 * `mmtel na-sync` / `mmtel cfg-sync` so an operator (and the test suite) can
 * force the work without waiting for the poll. */
void mm_sync_now(char *errbuf, size_t errlen);

void mm_sync_status(switch_stream_handle_t *stream);

#endif
