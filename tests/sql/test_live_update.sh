#!/bin/sh
# Live number-analysis updates: the node picks up database changes without an
# `mmtel reload`. Grows one section per task of the live-updates plan.
#
# Requires a running sandbox (tests/fs_sandbox/start_fs.sh), fs_cli and sqlite3.
set -e

cd "$(dirname "$0")/../.." || exit 1

FS_CLI=${FS_CLI:-fs_cli}
NA_DB=${NA_DB:-/tmp/mm_fs/db/mmtel_na.db}

$FS_CLI -x "status" >/dev/null 2>&1 || {
	echo "FAIL: no sandbox reachable via $FS_CLI -- start tests/fs_sandbox/start_fs.sh first" >&2
	exit 1
}

fail() { echo "FAIL: $1" >&2; exit 1; }

# --- Task 1: repeated rebuilds must not grow the process -----------------------
# Each `mmtel reload` builds a whole new index. Before snapshot pools existed,
# every one of them leaked its rows and its index into the config generation's
# pool. Twenty reloads makes that obvious in RSS; a stable RSS says the pools
# are being reclaimed.
FS_PID=$(pgrep -f 'freeswitch .*-conf' | head -1)
[ -n "$FS_PID" ] || fail "cannot find the sandbox freeswitch pid"

rss_before=$(awk '/VmRSS/ {print $2}' /proc/$FS_PID/status)
i=0
while [ $i -lt 20 ]; do
	$FS_CLI -x "mmtel reload" | grep -q '+OK' || fail "reload $i failed"
	i=$((i + 1))
done
rss_after=$(awk '/VmRSS/ {print $2}' /proc/$FS_PID/status)

# 20 reloads of the sandbox corpus leak roughly 20x the index size when pools
# are not reclaimed. A 20 MB ceiling is loose enough for allocator noise and
# tight enough to catch that.
growth=$((rss_after - rss_before))
[ "$growth" -lt 20480 ] || fail "RSS grew ${growth} kB over 20 reloads -- snapshot pools are leaking"

# The index must still be correct after all that swapping.
$FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi" \
	| grep -q 'operator=airtel' || fail "metadata lost after repeated reloads"

echo "test_live_update: all assertions passed"
