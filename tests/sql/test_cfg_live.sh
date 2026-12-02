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

# Live module-configuration updates: the node picks up database changes without
# an `mmtel reload`, and keeps working when the propagation message is lost.
#
# Requires a running sandbox (tests/fs_sandbox/start_fs.sh), fs_cli and sqlite3.
set -e

cd "$(dirname "$0")/../.." || exit 1

FS_CLI=${FS_CLI:-fs_cli}
CFG_DB=${CFG_DB:-/tmp/mm_fs/db/mmtel_cfg.db}
REDIS_PORT=${MMTEL_REDIS_PORT:-6390}

$FS_CLI -x "status" >/dev/null 2>&1 || {
	echo "FAIL: no sandbox reachable via $FS_CLI -- start tests/fs_sandbox/start_fs.sh first" >&2
	exit 1
}

fail() { echo "FAIL: $1" >&2; exit 1; }

bump() {  # bump <sql>
	rev=$(sqlite3 "$CFG_DB" "SELECT revision FROM cfg_config WHERE id=1;")
	sqlite3 "$CFG_DB" "$1; UPDATE cfg_config SET revision=$((rev + 1)) WHERE id=1;"
}

wait_revision() {  # wait_revision <target> <seconds>
	i=0; limit=$(( $2 * 10 ))
	while [ $i -lt $limit ]; do
		$FS_CLI -x "mmtel status" | grep -q "revision=$1" && return 0
		sleep 0.1
		i=$((i + 1))
	done
	return 1
}

# --- 1: a change reaches the node on the poll alone --------------------------
# No publish. This is the assertion that the poll, not the message, is the
# correctness mechanism.
before=$(sqlite3 "$CFG_DB" "SELECT revision FROM cfg_config WHERE id=1;")
bump "UPDATE cfg_param SET value='42' WHERE section='settings' AND name='max-diversions'"
wait_revision $((before + 1)) 10 || fail "poll did not pick up the change within 10s"

# --- 2: a publish beats the poll ---------------------------------------------
if command -v redis-cli >/dev/null 2>&1; then
	before=$(sqlite3 "$CFG_DB" "SELECT revision FROM cfg_config WHERE id=1;")
	$FS_CLI -x "mmtel status" | grep -q 'subscriber=up' \
		|| fail "subscriber is not connected to redis on port $REDIS_PORT"

	# Commit first, then publish. The message is a hint: arriving before the
	# commit means the node reads old rows and the poll corrects it.
	bump "UPDATE cfg_param SET value='43' WHERE section='settings' AND name='max-diversions'"
	redis-cli -p "$REDIS_PORT" PUBLISH mmtel:invalidate x >/dev/null
	# The sandbox debounce is 200ms; 2s fails long before the 2s poll could
	# mask a dead subscriber only if the poll is slower -- so assert on 1s.
	wait_revision $((before + 1)) 1 || fail "publish did not trigger a reload within 1s"

	# --- 3: a publish with no revision bump must not rebuild -----------------
	rebuilds_before=$($FS_CLI -x "mmtel status" | sed -n 's/.*rebuilds=\([0-9]*\).*/\1/p')
	redis-cli -p "$REDIS_PORT" PUBLISH mmtel:invalidate x >/dev/null
	sleep 1
	rebuilds_after=$($FS_CLI -x "mmtel status" | sed -n 's/.*rebuilds=\([0-9]*\).*/\1/p')
	[ "$rebuilds_before" = "$rebuilds_after" ] \
		|| fail "a publish with no revision bump caused a rebuild"
else
	echo "SKIP: redis-cli not installed, skipping publish assertions" >&2
fi

# --- 4: an invalid generation is rejected and the old one keeps serving ------
good=$($FS_CLI -x "mmtel status" | sed -n 's/.*revision=\([0-9]*\).*/\1/p')
bump "UPDATE cfg_param SET value='' WHERE section='settings' AND name='scscf-gateway'"
sleep 3
still=$($FS_CLI -x "mmtel status" | sed -n 's/.*revision=\([0-9]*\).*/\1/p')
[ "$good" = "$still" ] || fail "an invalid generation was swapped in (revision moved $good -> $still)"
$FS_CLI -x "mmtel status" | grep -q 'scscf' \
	|| fail "the previous generation stopped serving after a rejected reload"

# Repair, and confirm the node recovers on its own.
bump "UPDATE cfg_param SET value='scscf' WHERE section='settings' AND name='scscf-gateway'"
wait_revision "$(sqlite3 "$CFG_DB" 'SELECT revision FROM cfg_config WHERE id=1;')" 10 \
	|| fail "the node did not recover after the config was repaired"

# --- 5: an over-cap list is rejected, not truncated --------------------------
good=$($FS_CLI -x "mmtel status" | sed -n 's/.*revision=\([0-9]*\).*/\1/p')
sql=""
i=1
while [ $i -le 9 ]; do
	sql="$sql INSERT INTO cfg_li_endpoint (seq, name, x2, x3) VALUES ($((100 + i)), 'over-$i', 'sip:a', 'sip:b');"
	i=$((i + 1))
done
bump "$sql"
sleep 3
still=$($FS_CLI -x "mmtel status" | sed -n 's/.*revision=\([0-9]*\).*/\1/p')
[ "$good" = "$still" ] || fail "an over-cap cfg_li_endpoint list was accepted"
bump "DELETE FROM cfg_li_endpoint WHERE seq > 100"

# --- 6: a call in progress finishes on the generation it started with --------
# This is what refcounted generations buy. Without them, swapping the config
# under a live call frees the mm_settings_t that call is still reading.
command -v sipp >/dev/null 2>&1 || {
	echo "SKIP: sipp not installed, skipping the in-flight-reload assertion" >&2
	echo "test_cfg_live: all assertions passed"
	exit 0
}

sipp -sf tests/sipp/uac_wait.xml -m 1 -s 12345 127.0.0.1:5080 \
	-timeout 30s -trace_err >/dev/null 2>&1 &
SIPP_PID=$!
sleep 2

# fs_cli -x prints a leading blank line before "N total.", so this pulls the
# actual count line rather than head -1's blank first line.
calls=$($FS_CLI -x "show calls count" | awk '/ total\./{print $1}')
[ -n "$calls" ] && [ "$calls" -ge 1 ] || { kill $SIPP_PID 2>/dev/null; fail "no call is up to reload under"; }

# Three reloads while the call is up. Each builds and swaps a new generation.
i=0
while [ $i -lt 3 ]; do
	$FS_CLI -x "mmtel reload" | grep -q '+OK' || {
		kill $SIPP_PID 2>/dev/null; fail "reload $i failed while a call was up"; }
	i=$((i + 1))
done

still=$($FS_CLI -x "show calls count" | awk '/ total\./{print $1}')
[ -n "$still" ] && [ "$still" -ge 1 ] || { kill $SIPP_PID 2>/dev/null; fail "the call dropped across a reload"; }

$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null
wait $SIPP_PID 2>/dev/null || true

echo "test_cfg_live: all assertions passed"
