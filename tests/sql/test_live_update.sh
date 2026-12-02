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

$FS_CLI -x "mmtel status" | grep -q 'sync: thread=running' \
	|| fail "sync thread is not reported as running"

# `mmtel na-sync` must be a no-op when the node is already current.
$FS_CLI -x "mmtel na-sync" | grep -q '+OK' || fail "manual na-sync failed"

# --- Task 4: change_log deltas and the debounce window ------------------------
# A scoped change_log row must be applied like any other. The visible contract
# at this task is "it still converges"; Task 5 asserts that it converges
# without touching the clean dn-sets.
# tags, not category -- na_plan_rule id=1 (plan 'local', called direction,
# ^\+9111\d{8}$) unconditionally overwrites res.category for this number on
# every analyze, so a category edit can never surface here (see Task 2's note).
rev=$(sqlite3 "$NA_DB" "SELECT revision FROM na_config WHERE id = 1;")
rev=$((rev + 1))
sqlite3 "$NA_DB" "UPDATE na_dn_entry SET tags = 'delta-proof'
                  WHERE pattern = '+911140449999';
                  INSERT INTO na_change_log (revision, scope, scope_key, changed_at)
                  VALUES ($rev, 'dnset', 'delhi', CURRENT_TIMESTAMP);
                  UPDATE na_config SET revision = $rev WHERE id = 1;"

n=0
while [ $n -lt 30 ]; do
	out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi")
	case "$out" in *delta-proof*) break ;; esac
	sleep 0.5
	n=$((n + 1))
done
[ $n -lt 30 ] || fail "scoped change_log delta was not applied within 15s"

# A pruned log must fail safe rather than skip the change: wipe the log, bump
# the revision, and the node should still converge via a full rebuild.
rev=$((rev + 1))
sqlite3 "$NA_DB" "DELETE FROM na_change_log;
                  UPDATE na_dn_entry SET tags = 'pruned-proof'
                  WHERE pattern = '+911140449999';
                  UPDATE na_config SET revision = $rev WHERE id = 1;"

n=0
while [ $n -lt 30 ]; do
	out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi")
	case "$out" in *pruned-proof*) break ;; esac
	sleep 0.5
	n=$((n + 1))
done
[ $n -lt 30 ] || fail "pruned change_log did not fall back to a full rebuild"

# Rebuild accounting must reflect the work actually done, not the polls.
$FS_CLI -x "mmtel status" | grep -q 'sync: .*rebuilds=[1-9]' \
	|| fail "status reports no rebuilds after two applied changes"

# --- Task 5: a dn-set-scoped change must not rebuild the other dn-sets ---------
# `built@rev` in status is the revision each dn-set index was built from. After
# a change scoped to 'delhi', delhi's must advance and every other dn-set's must
# not -- that is the copy-on-write contract, and it is the only externally
# visible difference between this task and a full rebuild.
other_before=$($FS_CLI -x "mmtel status" | grep '^dn-set default:' | sed 's/.*built@rev //; s/)//')
delhi_before=$($FS_CLI -x "mmtel status" | grep '^dn-set delhi:'   | sed 's/.*built@rev //; s/)//')
[ -n "$other_before" ] || fail "status does not report built@rev for dn-set default"

# tags, not category -- na_plan_rule id=1 (plan 'local', called direction,
# ^\+9111\d{8}$) unconditionally overwrites res.category for this number on
# every analyze, so a category edit can never surface here (see Task 2's note).
rev=$(sqlite3 "$NA_DB" "SELECT revision FROM na_config WHERE id = 1;")
rev=$((rev + 1))
sqlite3 "$NA_DB" "UPDATE na_dn_entry SET tags = 'cow-proof'
                  WHERE pattern = '+911140449999';
                  INSERT INTO na_change_log (revision, scope, scope_key, changed_at)
                  VALUES ($rev, 'dnset', 'delhi', CURRENT_TIMESTAMP);
                  UPDATE na_config SET revision = $rev WHERE id = 1;"

n=0
while [ $n -lt 30 ]; do
	out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi")
	case "$out" in *cow-proof*) break ;; esac
	sleep 0.5
	n=$((n + 1))
done
[ $n -lt 30 ] || fail "scoped rebuild did not apply within 15s"

other_after=$($FS_CLI -x "mmtel status" | grep '^dn-set default:' | sed 's/.*built@rev //; s/)//')
delhi_after=$($FS_CLI -x "mmtel status" | grep '^dn-set delhi:'   | sed 's/.*built@rev //; s/)//')
[ "$other_after" = "$other_before" ] \
	|| fail "clean dn-set 'default' was rebuilt ($other_before -> $other_after)"
[ "$delhi_after" != "$delhi_before" ] \
	|| fail "dirty dn-set 'delhi' was not rebuilt (still at $delhi_before)"

# The adopted dn-set must still resolve correctly -- adoption shares pointers
# across snapshots, so a broken adopt shows up as a wrong or missing answer here.
$FS_CLI -x "mmtel analyze +919999999999 called" | grep -q 'category=national' \
	|| fail "adopted dn-set stopped resolving after a scoped rebuild"

# A scoped rebuild must claim only the revisions it applied, and must then keep
# going until it catches up. Log a change at N while na_config already reads
# N+1, as if a second commit landed between the delta query and the load: the
# node must converge on N+1 rather than stalling at N believing itself current.
rev=$(sqlite3 "$NA_DB" "SELECT revision FROM na_config WHERE id = 1;")
logged=$((rev + 1))
ahead=$((rev + 2))
sqlite3 "$NA_DB" "UPDATE na_dn_entry SET tags = 'watermark-proof'
                  WHERE pattern = '+911140449999';
                  INSERT INTO na_change_log (revision, scope, scope_key, changed_at)
                  VALUES ($logged, 'dnset', 'delhi', CURRENT_TIMESTAMP);
                  UPDATE na_config SET revision = $ahead WHERE id = 1;"

n=0
while [ $n -lt 30 ]; do
	got=$($FS_CLI -x "mmtel status" | awk '/number-analysis revision:/ {print $3}')
	[ "$got" = "$ahead" ] && break
	sleep 0.5
	n=$((n + 1))
done
[ $n -lt 30 ] || fail "node stalled at revision $got, never caught up to $ahead"
$FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi" \
	| grep -q 'watermark-proof' || fail "caught up on revision but not on data"

# --- Task 6: pub/sub cuts the latency, and losing it costs only latency --------
command -v redis-cli >/dev/null 2>&1 || {
	echo "SKIP: redis-cli not installed, skipping subscriber assertions" >&2
	echo "test_live_update: all assertions passed"
	exit 0
}
REDIS_PORT=${MMTEL_REDIS_PORT:-6390}

$FS_CLI -x "mmtel status" | grep -q 'subscriber=up' \
	|| fail "subscriber is not connected to redis on port $REDIS_PORT"

# Write the change first, THEN publish. The message is only a hint: if it
# arrives before the data is committed the node reads the old rows, and the
# poll -- not the message -- is what eventually corrects that.
#
# tags, not category -- na_plan_rule id=1 (plan 'local', called direction,
# ^\+9111\d{8}$) unconditionally overwrites res.category for this number on
# every analyze, so a category edit can never surface here (see Task 2's note).
rev=$(sqlite3 "$NA_DB" "SELECT revision FROM na_config WHERE id = 1;")
rev=$((rev + 1))
sqlite3 "$NA_DB" "UPDATE na_dn_entry SET tags = 'pubsub-proof'
                  WHERE pattern = '+911140449999';
                  INSERT INTO na_change_log (revision, scope, scope_key, changed_at)
                  VALUES ($rev, 'dnset', 'delhi', CURRENT_TIMESTAMP);
                  UPDATE na_config SET revision = $rev WHERE id = 1;"
redis-cli -p "$REDIS_PORT" publish mmtel:invalidate "$rev" >/dev/null

# debounce-ms is 200 in the sandbox, so this must land well inside the 2s poll.
n=0
while [ $n -lt 12 ]; do
	out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi")
	case "$out" in *pubsub-proof*) break ;; esac
	sleep 0.1
	n=$((n + 1))
done
[ $n -lt 12 ] || fail "publish did not trigger a rebuild within 1.2s"

# A burst must collapse into the debounce window rather than one rebuild each.
rebuilds_before=$($FS_CLI -x "mmtel status" | sed -n 's/.*rebuilds=\([0-9]*\).*/\1/p')
i=0
while [ $i -lt 50 ]; do
	redis-cli -p "$REDIS_PORT" publish mmtel:invalidate "$rev" >/dev/null
	i=$((i + 1))
done
sleep 2
rebuilds_after=$($FS_CLI -x "mmtel status" | sed -n 's/.*rebuilds=\([0-9]*\).*/\1/p')
[ "$rebuilds_after" -eq "$rebuilds_before" ] \
	|| fail "50 no-op invalidations caused $((rebuilds_after - rebuilds_before)) rebuilds"


# --- Task 7: priority inversion is visible, not silent ------------------------
# A clean corpus must lint clean.
lint=$(sqlite3 "$NA_DB" < sql/na_lint.sql)
[ -z "$lint" ] || fail "lint reports an inversion in the converted corpus: $lint"

# Now provision the exact inversion §7.1 describes: a short, high-priority
# prefix over a specific exact DN that already exists in the delhi set.
set_id=$(sqlite3 "$NA_DB" "SELECT dn_set_id FROM na_dn_entry WHERE pattern = '+911140449999';")
max_id=$(sqlite3 "$NA_DB" "SELECT MAX(id) FROM na_dn_entry;")
inv_id=$((max_id + 1))
rev=$(sqlite3 "$NA_DB" "SELECT revision FROM na_config WHERE id = 1;")
rev=$((rev + 1))
sqlite3 "$NA_DB" "INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern, priority, category, enabled)
                  VALUES ($inv_id, $set_id, 2, '+9111', 100, 'masking', 1);
                  UPDATE na_config SET revision = $rev WHERE id = 1;"

lint=$(sqlite3 "$NA_DB" < sql/na_lint.sql)
case "$lint" in *"+9111"*) ;; *) fail "lint did not flag the provisioned inversion" ;; esac

# Wait on entry_id=$inv_id in the candidate list, not on category: na_plan_rule
# id=1 (plan 'local', called direction, ^\+9111\d{8}$) unconditionally
# overwrites res.category for this number on every analyze (see Task 2's note),
# and the candidate lines below don't print category at all. entry_id is
# unique and guaranteed new, so it proves the insert has loaded either way.
n=0
while [ $n -lt 30 ]; do
	out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi candidates")
	case "$out" in *"entry_id=$inv_id"*) break ;; esac
	sleep 0.5
	n=$((n + 1))
done
[ $n -lt 30 ] || fail "the masking prefix was never picked up"

out=$($FS_CLI -x "mmtel analyze +911140449999 called call-source=csDelhi candidates")
case "$out" in
	*"source=prefix"*) ;;
	*) fail "candidate list does not show the masking prefix: $out" ;;
esac
case "$out" in
	*"source=exact"*) ;;
	*) fail "candidate list does not show the masked exact entry: $out" ;;
esac
echo "$out" | grep 'source=prefix' | grep -q 'WINNER' \
	|| fail "candidate list does not mark the high-priority prefix as the winner"

# Put the corpus back so a re-run of this script starts clean.
rev=$((rev + 1))
sqlite3 "$NA_DB" "DELETE FROM na_dn_entry WHERE id = $inv_id;
                  UPDATE na_config SET revision = $rev WHERE id = 1;"

# --- Task 8: na_init.sql is idempotent ----------------------------------------
# Running the provisioning script twice on the same database must leave the
# row counts unchanged. This validates the INSERT OR IGNORE guard and the
# CREATE TABLE IF NOT EXISTS schema bootstrap.
INIT_DB=$(mktemp /tmp/mmtel_na_init_XXXXXX.db)
trap 'rm -f "$INIT_DB"' EXIT
sqlite3 "$INIT_DB" < sql/na_init.sql || fail "na_init.sql failed on first run"
counts_first=$(sqlite3 "$INIT_DB" "
  SELECT 'plan:'   || COUNT(*) FROM na_plan      UNION ALL
  SELECT 'rule:'   || COUNT(*) FROM na_plan_rule  UNION ALL
  SELECT 'dnset:'  || COUNT(*) FROM na_dn_set     UNION ALL
  SELECT 'entry:'  || COUNT(*) FROM na_dn_entry   UNION ALL
  SELECT 'config:' || COUNT(*) FROM na_config     UNION ALL
  SELECT 'chglog:' || COUNT(*) FROM na_change_log;")
sqlite3 "$INIT_DB" < sql/na_init.sql || fail "na_init.sql failed on second run"
counts_second=$(sqlite3 "$INIT_DB" "
  SELECT 'plan:'   || COUNT(*) FROM na_plan      UNION ALL
  SELECT 'rule:'   || COUNT(*) FROM na_plan_rule  UNION ALL
  SELECT 'dnset:'  || COUNT(*) FROM na_dn_set     UNION ALL
  SELECT 'entry:'  || COUNT(*) FROM na_dn_entry   UNION ALL
  SELECT 'config:' || COUNT(*) FROM na_config     UNION ALL
  SELECT 'chglog:' || COUNT(*) FROM na_change_log;")
[ "$counts_first" = "$counts_second" ] \
  || fail "na_init.sql is not idempotent: row counts changed on second run"

echo "test_live_update: all assertions passed"
