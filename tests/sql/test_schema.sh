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

# Loads the schema and sample data into a scratch SQLite database and asserts
# the shape the C loader depends on. SQLite is the strictest portability check
# available without a server, and it is the engine the equivalence test uses.
set -e

cd "$(dirname "$0")/../.." || exit 1
test -f sql/na_schema.sql || { echo "FAIL: cannot find sql/na_schema.sql (run from the project root)" >&2; exit 1; }

DB=$(mktemp -u /tmp/na_schema_test.XXXXXX.db)
trap 'rm -f "$DB"' EXIT

sqlite3 "$DB" < sql/na_schema.sql
sqlite3 "$DB" < sql/na_sample.sql

check() {
	got=$(sqlite3 "$DB" "$2")
	if [ "$got" != "$3" ]; then
		echo "FAIL: $1 -- expected '$3', got '$got'" >&2
		exit 1
	fi
}

check "dn entries loaded"   "SELECT COUNT(*) FROM na_dn_entry;" "5"
check "plan rules loaded"   "SELECT COUNT(*) FROM na_plan_rule;" "9"
check "local falls back to global-dn" \
	"SELECT p2.name FROM na_plan p1 JOIN na_plan p2 ON p1.fallback_plan_id = p2.id WHERE p1.name='local';" \
	"global-dn"
check "global-dn is terminal" \
	"SELECT COUNT(*) FROM na_plan WHERE name='global-dn' AND fallback_plan_id IS NULL;" "1"
check "default dn-set resolves" \
	"SELECT d.name FROM na_config c JOIN na_dn_set d ON c.default_dn_set_id = d.id;" "default"
check "wildcard location rule sorts last" \
	"SELECT name FROM na_location_rule WHERE enabled=1 ORDER BY priority DESC, id LIMIT 1;" \
	"delhi-lte"
check "every dn-set has a plan" \
	"SELECT COUNT(*) FROM na_dn_set s LEFT JOIN na_plan p ON s.plan_id=p.id WHERE p.id IS NULL;" "0"
check "no dn entry is both pattern and range" \
	"SELECT COUNT(*) FROM na_dn_entry WHERE pattern IS NOT NULL AND range_start IS NOT NULL;" "0"
check "range entries carry both bounds" \
	"SELECT COUNT(*) FROM na_dn_entry WHERE match_type=3 AND (range_start IS NULL OR range_end IS NULL);" "0"
check "substitute rules carry a template" \
	"SELECT COUNT(*) FROM na_plan_rule WHERE match_mode=3 AND replace_tpl IS NULL;" "0"
check "dn entry attributes load by key" \
	"SELECT avalue FROM na_dn_entry_attr WHERE entry_id=2 AND akey='operator';" \
	"airtel"
check "an entry can carry several attributes" \
	"SELECT COUNT(*) FROM na_dn_entry_attr WHERE entry_id=2;" "2"
check "attributes reference a real entry" \
	"SELECT COUNT(*) FROM na_dn_entry_attr a LEFT JOIN na_dn_entry e ON a.entry_id=e.id WHERE e.id IS NULL;" \
	"0"
check "change log carries scope and revision" \
	"SELECT scope FROM na_change_log WHERE revision=1;" "all"
check "change log scope_key is nullable" \
	"SELECT COUNT(*) FROM na_change_log WHERE scope_key IS NULL;" "1"

echo "test_schema: all assertions passed"
