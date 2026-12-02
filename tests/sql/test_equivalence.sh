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

# Behavioural equivalence check for the XML -> SQL number-analysis migration.
#
# Runs a number corpus through `mmtel analyze` against a running sandbox and
# asserts the categories, dn-sets and normalisations the legacy XML produced.
# A failing assertion means the migration CHANGED ROUTING BEHAVIOUR -- investigate
# it, do not adjust the expectation to match.
#
# The sandbox seeds its own database in start_fs.sh from
# tests/fs_sandbox/na_legacy.xml, so this script only reads. It deliberately
# does NOT patch tests/fs_sandbox/conf/freeswitch.xml: an earlier version did,
# and a run that died mid-way left the tracked config modified in the repo.
#
# Requires a running sandbox (tests/fs_sandbox/start_fs.sh) and fs_cli.
set -e

cd "$(dirname "$0")/../.." || exit 1

FS_CLI=${FS_CLI:-fs_cli}

$FS_CLI -x "status" >/dev/null 2>&1 || {
	echo "FAIL: no sandbox reachable via $FS_CLI -- start tests/fs_sandbox/start_fs.sh first" >&2
	exit 1
}

# Guard against asserting a green run against a module that never loaded its
# index: every corpus case below would report dn_set= and category=unknown.
if $FS_CLI -x "mmtel status" 2>&1 | grep -qi "no index loaded"; then
	echo "FAIL: mod_mmtel has no number-analysis index loaded" >&2
	$FS_CLI -x "mmtel status" >&2
	exit 1
fi

fail() {
	echo "FAIL: $1" >&2
	shift
	[ $# -gt 0 ] && $FS_CLI -x "$1" >&2
	exit 1
}

# expect NUMBER DIRECTION FIELD EXPECTED [EXTRA_ARGS]
expect() {
	cmd="mmtel analyze $1 $2${5:+ $5}"
	got=$($FS_CLI -x "$cmd" | sed -n "s/.*$3=\([^ ]*\).*/\1/p" | head -1)
	[ "$got" = "$4" ] || fail "$cmd -- $3: expected '$4', got '$got'" "$cmd"
}

# expect_meta NUMBER DIRECTION_AND_ARGS KEY EXPECTED
expect_meta() {
	cmd="mmtel analyze $1 $2"
	got=$($FS_CLI -x "$cmd" | sed -n "s/^  meta: $3=\(.*\)/\1/p" | head -1)
	[ "$got" = "$4" ] || fail "$cmd -- meta:$3: expected '$4', got '$got'" "$cmd"
}

# --- dn-set membership and the local plan ------------------------------------
# No PANI and no call-source: location resolution finds nothing and degrades to
# the default dn-set, whose prefix +91114044 this number matches. Local plan
# rule 1 (called, ^\+9111\d{8}$) then fires.
expect "+911140445250" called dn_set   "default"
expect "+911140445250" called category "local"

# With a call-source, the wildcard combine (token="*") resolves to delhi-any,
# which maps to the delhi dn-set. This is the path the specific-token rule
# would win if a PANI cell id were present.
expect "+911140445250" called dn_set   "delhi"     "call-source=csDelhi"
expect "+911140445250" called location "delhi-any" "call-source=csDelhi"

# Exact-match entry, and the calling direction taking a different rule.
expect "+911140449999" called category "local"

# calling is NOT "local". Rule 1 is called-only so it is skipped, rule 2 needs
# +9122, and rule 3 (both, ^\+91\d{10}$) matches before the catch-all rule 4
# (calling, ^\+\d+$) is ever reached -- so the answer is intra-local. First
# match in document order wins per direction, exactly as the legacy
# apply_plan did. Verified against the fixture, not assumed.
expect "+911140449999" calling category "intra-local"
expect "+911140449999" calling rule     "2"

# --- non-members fall through to the global plan -----------------------------
expect "+442012345678" called category   "international"
expect "0091991234567" called category   "international"
expect "0091991234567" called normalized "+91991234567"
expect "09912345678"   called category   "national"
expect "09912345678"   called normalized "+919912345678"
expect "11612"         called category   "helpline"

# Not a member (default dn-set holds prefix +91114044, which this does not
# match), so it takes the global plan directly rather than the fallback chain.
expect "+919999999999" called category "national"

# --- metadata injection ------------------------------------------------------
# start_fs.sh attaches these to the exact-match Delhi number. The legacy XML
# has no way to express metadata, so this is new capability rather than
# equivalence -- but it is the only end-to-end cover for mmtel_meta_*.
expect_meta "+911140449999" "called call-source=csDelhi" "operator"     "airtel"
expect_meta "+911140449999" "called call-source=csDelhi" "billing_zone" "metro"

echo "test_equivalence: all assertions passed"
