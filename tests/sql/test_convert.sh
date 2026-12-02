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

# Converts the sample XML, loads the result into SQLite, and asserts it
# describes the same configuration as the hand-written sql/na_sample.sql.
set -e

cd "$(dirname "$0")/../.." || exit 1
LEGACY=docs/samples/mmtel-number-analysis-legacy.xml
test -f "$LEGACY" || { echo "FAIL: cannot find $LEGACY (run from the project root)" >&2; exit 1; }

DB=$(mktemp -u /tmp/na_convert_test.XXXXXX.db)
OUT=$(mktemp /tmp/na_convert_test.XXXXXX.sql)
DNFILE=$(mktemp /tmp/na_convert_dn.XXXXXX)
XML=$(mktemp /tmp/na_convert_xml.XXXXXX)
BADXML=$(mktemp /tmp/na_convert_bad.XXXXXX)
trap 'rm -f "$DB" "$OUT" "$DNFILE" "$XML" "$BADXML"' EXIT

printf '+911140441111\n+911140442222\n\n' > "$DNFILE"
sed "s#/etc/mmtel/dn_delhi.txt#$DNFILE#" "$LEGACY" > "$XML"

python3 tools/na_convert.py "$XML" > "$OUT"
sqlite3 "$DB" < sql/na_schema.sql
sqlite3 "$DB" < "$OUT"

check() {
	got=$(sqlite3 "$DB" "$2")
	if [ "$got" != "$3" ]; then
		echo "FAIL: $1 -- expected '$3', got '$got'" >&2
		exit 1
	fi
}

check "two plans"          "SELECT COUNT(*) FROM na_plan;" "2"
check "nine plan rules"    "SELECT COUNT(*) FROM na_plan_rule;" "9"
check "three dn-sets"      "SELECT COUNT(*) FROM na_dn_set;" "3"

# The XML's dn file= attribute now points at a temp file with 2 entries;
# the sample has 5 non-file entries, so total is 7.
check "seven dn entries"    "SELECT COUNT(*) FROM na_dn_entry;" "7"

# Verify the file-sourced numbers became exact entries.
check "dn file= lines became exact entries" \
	"SELECT COUNT(*) FROM na_dn_entry WHERE match_type=1 AND pattern IN ('+911140441111','+911140442222');" \
	"2"
check "blank lines in a dn file are skipped" \
	"SELECT COUNT(*) FROM na_dn_entry WHERE pattern = '';" "0"

check "local falls back to global-dn" \
	"SELECT p2.name FROM na_plan p1 JOIN na_plan p2 ON p1.fallback_plan_id=p2.id WHERE p1.name='local';" \
	"global-dn"
check "global-dn terminates" \
	"SELECT COUNT(*) FROM na_plan WHERE name='global-dn' AND fallback_plan_id IS NULL;" "1"

check "access-type became an anchored regex" \
	"SELECT access_type_re FROM na_pani_rule;" '^3GPP-E-UTRAN-FDD$'
check "wildcard combine has NULL token_re" \
	"SELECT COUNT(*) FROM na_location_rule WHERE token_re IS NULL AND priority=0;" "1"
check "specific combine outranks the wildcard" \
	"SELECT location FROM na_location_rule ORDER BY priority DESC, id LIMIT 1;" "delhi-lte"

check "substitute rules got mode 3" \
	"SELECT COUNT(*) FROM na_plan_rule WHERE match_mode=3;" "2"
check "plain match rules got mode 2" \
	"SELECT COUNT(*) FROM na_plan_rule WHERE match_mode=2;" "7"
check "called-only rules got direction 2" \
	"SELECT COUNT(*) FROM na_plan_rule WHERE direction=2;" "4"
check "calling-only rule got direction 1" \
	"SELECT COUNT(*) FROM na_plan_rule WHERE direction=1;" "1"

check "range stored without a leading +" \
	"SELECT range_start FROM na_dn_entry WHERE match_type=3;" "911140445200"
check "default dn-set is 'default'" \
	"SELECT d.name FROM na_config c JOIN na_dn_set d ON c.default_dn_set_id=d.id;" "default"

# Rule ordering within a plan must survive as seq.
check "local plan rule order preserved" \
	"SELECT group_concat(category) FROM (SELECT category FROM na_plan_rule r JOIN na_plan p ON r.plan_id=p.id WHERE p.name='local' ORDER BY seq);" \
	"local,local,intra-local,local"

# A dn file that cannot be read must abort the conversion, not silently
# emit fewer entries.
sed "s#/etc/mmtel/dn_delhi.txt#/nonexistent/definitely_not_here.txt#" \
	"$LEGACY" > "$BADXML"
if python3 tools/na_convert.py "$BADXML" >/dev/null 2>&1; then
	echo "FAIL: converter accepted an unreadable dn file= instead of aborting" >&2
	exit 1
fi

echo "test_convert: all assertions passed"
