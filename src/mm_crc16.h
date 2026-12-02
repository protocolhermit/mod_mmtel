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

#ifndef MM_CRC16_H
#define MM_CRC16_H
#include <stddef.h>
#include <stdint.h>

/* CRC16-CCITT (XMODEM): poly 0x1021, init 0x0000 — the Redis Cluster algorithm. */
uint16_t mm_crc16(const char *buf, size_t len);

/* Redis Cluster hash slot for key (0..16383). Honours a {hash-tag}: if key holds
 * "{...}" with a non-empty inner substring, only that substring is hashed. */
int mm_key_hash_slot(const char *key);

#endif
