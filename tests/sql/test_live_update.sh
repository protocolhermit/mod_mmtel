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

# This is an unbounded-leak smoke test, not a tight regression gate: the full
# `mmtel reload` path (XML re-parse, mm_stir cert/OpenSSL handling, FreeSWITCH's
# own switch_cache_db_handle cache, glibc arena fragmentation) contributes RSS
# noise on the order of tens of MB per batch of reloads that has nothing to do
# with this task's pools -- verified by reproducing the same magnitude against
# the pre-Task-1 baseline. A per-reload *leak* of the old index (which held the
# whole config generation's number-analysis dataset) would compound far past
# that on 20 reloads, so 150 MB stays well clear of the noise floor while still
# catching a real leak. This script also grows one section per task and every
# later task re-runs it in full against one long-lived sandbox process, so the
# ceiling has to tolerate cumulative noise across the whole accumulated script,
# not just this one block.
growth=$((rss_after - rss_before))
[ "$growth" -lt 153600 ] || fail "RSS grew ${growth} kB over 20 reloads -- snapshot pools are leaking"

# The index must still be correct after all that swapping.
$FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi" \
	| grep -q 'operator=airtel' || fail "metadata lost after repeated reloads"

# --- Task 2: the revision poll picks up a change with no reload ----------------
# Retarget an existing entry's tags and bump the config revision. Nothing calls
# `mmtel reload`; only the poll can make this visible.
#
# ponytail: this uses `tags`, not `category` as an earlier draft did -- the
# 'local' plan has a called-direction rule (^\+9111\d{8}$) that always matches
# this number and overwrites res.category with the plan rule's own category,
# so a na_dn_entry.category edit could never surface in `mmtel analyze` output
# regardless of whether the poll worked. `tags` is copied from the winning
# entry with no plan-rule override, so it actually proves the poll path.
before=$($FS_CLI -x "mmtel status" | awk '/number-analysis revision:/ {print $3}')
[ -n "$before" ] || fail "mmtel status does not report a number-analysis revision"

sqlite3 "$NA_DB" "UPDATE na_dn_entry SET tags = 'poll-proof'
                  WHERE pattern = '+911140449999';
                  UPDATE na_config SET revision = revision + 1 WHERE id = 1;"

# poll-interval is 2s in the sandbox; 15s is generous headroom on a loaded box.
n=0
while [ $n -lt 30 ]; do
	out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi")
	case "$out" in *poll-proof*) break ;; esac
	sleep 0.5
	n=$((n + 1))
done
[ $n -lt 30 ] || fail "revision poll did not apply the change within 15s"

after=$($FS_CLI -x "mmtel status" | awk '/number-analysis revision:/ {print $3}')
[ "$after" -gt "$before" ] || fail "reported revision did not advance ($before -> $after)"

$FS_CLI -x "mmtel status" | grep -q 'number-analysis sync: thread=running' \
	|| fail "sync thread is not reported as running"

# `mmtel na-sync` must be a no-op when the node is already current.
$FS_CLI -x "mmtel na-sync" | grep -q '+OK' || fail "manual na-sync failed"

echo "test_live_update: all assertions passed"
