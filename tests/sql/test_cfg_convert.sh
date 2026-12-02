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

# Converts the legacy full mmtel.conf and asserts the result describes the same
# configuration as the hand-written sql/cfg_sample.sql. This is the test that
# says the migration is lossless.
set -e

cd "$(dirname "$0")/../.." || exit 1
LEGACY=docs/samples/mmtel-legacy-full.xml
test -f "$LEGACY" || { echo "FAIL: cannot find $LEGACY (run from the project root)" >&2; exit 1; }

DB=$(mktemp -u /tmp/cfg_convert_test.XXXXXX.db)
REF=$(mktemp -u /tmp/cfg_convert_ref.XXXXXX.db)
OUT=$(mktemp /tmp/cfg_convert_test.XXXXXX.sql)
STUB=$(mktemp /tmp/cfg_convert_stub.XXXXXX.xml)
trap 'rm -f "$DB" "$REF" "$OUT" "$STUB"' EXIT

python3 tools/cfg_convert.py "$LEGACY" > "$OUT" 2> "$STUB"
sqlite3 "$DB" < sql/cfg_schema.sql
sqlite3 "$DB" < "$OUT"

sqlite3 "$REF" < sql/cfg_schema.sql
sqlite3 "$REF" < sql/cfg_sample.sql

fail() { echo "FAIL: $1" >&2; exit 1; }

check() {
	got=$(sqlite3 "$DB" "$2")
	if [ "$got" != "$3" ]; then
		echo "FAIL: $1 -- expected '$3', got '$got'" >&2
		exit 1
	fi
}

# The converted database and the hand-written sample must agree on every
# scalar. Comparing the full row sets catches a dropped section, a renamed
# parameter and a wrong default in one assertion.
diff_out=$(
	sqlite3 "$DB"  "SELECT section||'|'||name||'|'||value FROM cfg_param ORDER BY 1;" > /tmp/cfg_a.$$
	sqlite3 "$REF" "SELECT section||'|'||name||'|'||value FROM cfg_param ORDER BY 1;" > /tmp/cfg_b.$$
	diff /tmp/cfg_a.$$ /tmp/cfg_b.$$ || true
	rm -f /tmp/cfg_a.$$ /tmp/cfg_b.$$
)
[ -z "$diff_out" ] || fail "converted cfg_param differs from sql/cfg_sample.sql:
$diff_out"

check "three emergency numbers"   "SELECT COUNT(*) FROM cfg_emergency_number;" "3"
check "three MPS namespaces"      "SELECT COUNT(*) FROM cfg_priority_namespace;" "3"
check "two visited networks"      "SELECT COUNT(*) FROM cfg_roaming_visited;" "2"
check "one LI endpoint"           "SELECT COUNT(*) FROM cfg_li_endpoint;" "1"
check "five announcements"        "SELECT COUNT(*) FROM cfg_announcement;" "5"
check "one wildcard"              "SELECT COUNT(*) FROM cfg_wildcard;" "1"

# q() must not mangle backslashes for the engine this suite actually loads
# into (sqlite3, which -- like PostgreSQL's default standard_conforming_strings
# -- treats backslash as a literal character in a single-quoted string). This
# wildcard's match_expr carries two backslashes in the source XML; they must
# survive the convert+load round trip byte-for-byte.
check "backslash-bearing wildcard survives sqlite round trip" \
	"SELECT match_expr FROM cfg_wildcard;" '^sip:\+91119\d{4}@'
check "two LNP maps"              "SELECT COUNT(*) FROM cfg_lnp_map;" "2"
check "one ENUM map"              "SELECT COUNT(*) FROM cfg_enum_map;" "1"
check "one pinned STIR cert"      "SELECT COUNT(*) FROM cfg_stir_cert;" "1"
check "four IM-SSF triggers"      "SELECT COUNT(*) FROM cfg_imssf_trigger;" "4"

# Document order becomes seq. The LBO entry is first in the XML and must stay
# first, because mm_roam.c takes the first match.
check "visited order preserved" \
	"SELECT policy FROM cfg_roaming_visited ORDER BY seq LIMIT 1;" "lbo"
check "anchor attribute survives" \
	"SELECT anchor FROM cfg_roaming_visited WHERE policy='trf';" "1"

# Sections present in the XML are enabled; ones absent are not listed at all.
check "stir section enabled"  "SELECT enabled FROM cfg_section WHERE section='stir';" "1"
check "ics absent from the legacy file" \
	"SELECT COUNT(*) FROM cfg_section WHERE section='ics';" "0"

# The stub on stderr must be loadable XML carrying the bootstrap only.
grep -q '<config>' "$STUB" || fail "the emitted stub has no <config> block"
grep -q 'redis-host' "$STUB" || fail "the emitted stub has no redis-host"
grep -q 'scscf-gateway' "$STUB" && fail "the emitted stub still carries scscf-gateway"

# A section the converter does not know must abort rather than be dropped.
BAD=$(mktemp /tmp/cfg_convert_bad.XXXXXX.xml)
sed 's|</configuration>|<unknown-section a="b"/></configuration>|' "$LEGACY" > "$BAD"
if python3 tools/cfg_convert.py "$BAD" > /dev/null 2>&1; then
	rm -f "$BAD"
	fail "converter silently dropped an unknown section"
fi
rm -f "$BAD"

echo "test_cfg_convert: all assertions passed"
