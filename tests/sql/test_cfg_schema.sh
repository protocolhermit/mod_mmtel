#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
#
# mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
# Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

# Loads the config schema and sample into a scratch SQLite database and asserts
# the shape src/mm_cfg_db.c depends on: column order, presence rows, ordering
# columns, and the single-row revision table.
set -e

cd "$(dirname "$0")/../.." || exit 1
test -f sql/cfg_schema.sql || { echo "FAIL: cannot find sql/cfg_schema.sql (run from the project root)" >&2; exit 1; }

DB=$(mktemp -u /tmp/cfg_schema_test.XXXXXX.db)
trap 'rm -f "$DB"' EXIT

sqlite3 "$DB" < sql/cfg_schema.sql
sqlite3 "$DB" < sql/cfg_sample.sql

check() {
	got=$(sqlite3 "$DB" "$2")
	if [ "$got" != "$3" ]; then
		echo "FAIL: $1 -- expected '$3', got '$got'" >&2
		exit 1
	fi
}

check "revision table holds exactly one row" \
	"SELECT COUNT(*) FROM cfg_config;" "1"
check "scscf-gateway is present" \
	"SELECT value FROM cfg_param WHERE section='settings' AND name='scscf-gateway';" \
	"scscf"
check "section+name is unique" \
	"SELECT COUNT(*) FROM (SELECT section, name FROM cfg_param GROUP BY section, name HAVING COUNT(*) > 1);" \
	"0"
check "three emergency numbers" \
	"SELECT COUNT(*) FROM cfg_emergency_number;" "3"
check "emergency numbers carry distinct seq" \
	"SELECT COUNT(DISTINCT seq) FROM cfg_emergency_number;" "3"
check "roaming visited ordering is total" \
	"SELECT COUNT(DISTINCT seq) FROM cfg_roaming_visited;" \
	"$(sqlite3 "$DB" 'SELECT COUNT(*) FROM cfg_roaming_visited;')"
check "wildcard ordering is total" \
	"SELECT COUNT(DISTINCT seq) FROM cfg_wildcard;" \
	"$(sqlite3 "$DB" 'SELECT COUNT(*) FROM cfg_wildcard;')"
check "lbo visited entry sorts first" \
	"SELECT policy FROM cfg_roaming_visited ORDER BY seq LIMIT 1;" "lbo"
check "optional sections declare presence" \
	"SELECT COUNT(*) FROM cfg_section WHERE section IN ('emergency','priority','roaming','lawful-intercept','stir','im-ssf','ics');" \
	"7"
check "ics is present but disabled in the sample" \
	"SELECT enabled FROM cfg_section WHERE section='ics';" "0"
check "no list row exceeds its cap" \
	"SELECT (SELECT COUNT(*) FROM cfg_emergency_number) > 16
	     OR (SELECT COUNT(*) FROM cfg_priority_namespace) > 8
	     OR (SELECT COUNT(*) FROM cfg_roaming_visited) > 32
	     OR (SELECT COUNT(*) FROM cfg_li_endpoint) > 8
	     OR (SELECT COUNT(*) FROM cfg_announcement) > 8
	     OR (SELECT COUNT(*) FROM cfg_wildcard) > 32
	     OR (SELECT COUNT(*) FROM cfg_lnp_map) > 64
	     OR (SELECT COUNT(*) FROM cfg_enum_map) > 64
	     OR (SELECT COUNT(*) FROM cfg_stir_cert) > 8;" "0"
check "im-ssf triggers are the four armed DPs" \
	"SELECT GROUP_CONCAT(dp, ',') FROM (SELECT dp FROM cfg_imssf_trigger ORDER BY dp);" \
	"answer,disconnect,setup,ss"
check "announcements cover the ids the service logic needs" \
	"SELECT COUNT(*) FROM cfg_announcement WHERE id IN ('barred','acr','busy','unavailable','spam');" \
	"5"

echo "-- cfg_hook table present with defaults"
sqlite3 "$DB" "INSERT INTO cfg_hook (point) VALUES ('PRE_ANSWER');"
got=$(sqlite3 "$DB" "SELECT timeout_ms||':'||fail_policy||':'||max_response_bytes FROM cfg_hook WHERE point='PRE_ANSWER';")
[ "$got" = "50:open:65536" ] || { echo "FAIL cfg_hook defaults: $got"; exit 1; }

echo "test_cfg_schema: all assertions passed"
