#!/bin/bash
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

# One routed+charged call under valgrind; fail if a loss record blames mod_mmtel code.
set -u
DIR="$(cd "$(dirname "$0")" && pwd)"
VENV="$DIR/../../mod_diameter/tests/peer/venv"
VLOG=/tmp/mm_fs/valgrind.log
FS_CLI=/usr/local/freeswitch/bin/fs_cli

mkdir -p /tmp/mm_fs/log /tmp/mm_fs/db /tmp/mm_fs/run /tmp/mm_fs/certs
[ -f /tmp/mm_fs/certs/cert.pem ] || "$DIR/fs_sandbox/gen_certs.sh" || { echo "FAIL: certs"; exit 1; }
cp "$DIR/fs_sandbox/freeDiameter.conf" /tmp/mm_fs/
seq 0 99999 | awk '{printf "+91115%07d\n", $1}' > /tmp/mm_fs/dn_delhi.txt

# ── Seed the module configuration database. Unlike tests/fs_sandbox/start_fs.sh,
#    this script launches FreeSWITCH directly and previously did not seed
#    mmtel_cfg.db at all -- it only ever worked because a prior start_fs.sh run
#    had left one behind at the same path. On a clean box mm_config_load_and_swap's
#    DB read fails at boot, falls through to the redis last-good blob (also
#    empty on a clean box, since redis-server above starts with --save ''), and
#    mod_mmtel never loads. Seed it here, mirroring start_fs.sh's own block --
#    including cfg_hook_extra.sql, which is what gives PRE_ROUTING a hook row
#    (and the non-default breaker_threshold=3 / breaker_cooldown_secs=3 the
#    hook scenarios below rely on). This only covers cfg_hook's DSN (mmtel_cfg.db);
#    it does NOT make the whole run self-contained -- number-analysis's DSN
#    (mmtel_na.db, configured in fs_sandbox/conf/freeswitch.xml) still isn't
#    seeded here, so this script still depends on leftover state from a prior
#    tests/fs_sandbox/start_fs.sh run for that DB. Out of scope for this task
#    (which is about hook coverage specifically); a genuinely from-scratch run
#    still needs that fixed separately.
CFG_DB=/tmp/mm_fs/db/mmtel_cfg.db
rm -f "$CFG_DB"
sqlite3 "$CFG_DB" < "$DIR/../sql/cfg_schema.sql"
sqlite3 "$CFG_DB" < "$DIR/../sql/cfg_sample.sql"
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='scscf' WHERE section='settings' AND name='scscf-gateway';"
sqlite3 "$CFG_DB" < "$DIR/fs_sandbox/cfg_ics_extra.sql"
sqlite3 "$CFG_DB" < "$DIR/fs_sandbox/cfg_hook_extra.sql"
# cfg_hook_extra.sql ships PRE_ROUTING disabled (sandbox default); turn it on
# for this run so the first hook scenario is already live at boot.
sqlite3 "$CFG_DB" "UPDATE cfg_hook SET enabled=1 WHERE point='PRE_ROUTING';"

redis-server --port 6390 --save '' --appendonly no >/tmp/mm_fs/redis.log 2>&1 & REDIS=$!
"$VENV/bin/python" "$DIR/peer/mmtel_peer.py" normal >/tmp/mm_fs/peer.log 2>&1 & PEER=$!
# hook_peer.py (Task 10's stub external-policy-hook server): plain python3, not
# the venv -- it's stdlib-only, same as run_integration.sh's start_hook_peer.
# Its mode is fixed for the process's lifetime, so the hook scenarios below
# restart it inline whenever they need a different plan.
HOOK_LOG=/tmp/mm_fs/hook.log
python3 "$DIR/peer/hook_peer.py" continue >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 2

# ── SP12: bring up primary + DR clusters and inject the <ha> block so the run
#          exercises the cluster client + DR failover code under the leak gate. ──
"$DIR/cluster/start_cluster.sh" 7000 3 /tmp/mm_fs/cl_primary
"$DIR/cluster/start_cluster.sh" 7100 3 /tmp/mm_fs/cl_dr
VG_CONF="$DIR/fs_sandbox/conf/freeswitch.xml"
cp "$VG_CONF" "$VG_CONF.vgsave"
python3 - "$VG_CONF" <<'PY'
import sys,re
f=sys.argv[1]; s=open(f).read()
ha='''      <ha redis-cluster="true" failover-threshold="2" failback-probe-secs="5">
        <primary>
          <node host="127.0.0.1" port="7000"/>
          <node host="127.0.0.1" port="7001"/>
          <node host="127.0.0.1" port="7002"/>
        </primary>
        <dr>
          <node host="127.0.0.1" port="7100"/>
          <node host="127.0.0.1" port="7101"/>
          <node host="127.0.0.1" port="7102"/>
        </dr>
      </ha>
'''
s=re.sub(r'(<configuration name="mmtel\.conf"[^>]*>(?:(?!<settings>).)*?)(<settings>)',
         r'\1'+ha+r'\2', s, count=1, flags=re.DOTALL)
open(f,'w').write(s)
PY

valgrind --leak-check=full --log-file="$VLOG" \
  /usr/local/freeswitch/bin/freeswitch -nf -nonat \
  -conf "$DIR/fs_sandbox/conf" -log /tmp/mm_fs/log -db /tmp/mm_fs/db -run /tmp/mm_fs/run &
FS=$!
echo "Waiting for FreeSWITCH under valgrind (up to 120s)..."
for i in $(seq 1 60); do $FS_CLI -x "status" 2>/dev/null | grep -q UP && break; sleep 2; done
if ! $FS_CLI -x "status" 2>/dev/null | grep -q UP; then
	echo "FAIL: FreeSWITCH did not start under valgrind"
	kill $FS 2>/dev/null; kill $PEER 2>/dev/null; sleep 2; kill -9 $PEER 2>/dev/null
	kill $REDIS 2>/dev/null
	exit 1
fi
sleep 6

# ── 1. Plain routed + charged call ──────────────────────────────────────────
printf 'SEQUENTIAL\n+911140445001;+911140445007;4000;term\n' > /tmp/mm_fs/uac.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac.csv \
	-m 1 -l 1 -timeout 120s -p 5061 >/dev/null 2>&1
sleep 4

# ── 1b. External policy hook engine: every early-return path under the leak
#         gate. PRE_ROUTING is already enabled (seeded above) with
#         breaker_threshold=3 / breaker_cooldown_secs=3 from cfg_hook_extra.sql.
#         hook_peer.py's mode is fixed for its process lifetime, so switching
#         plans below means killing and relaunching it -- the same
#         restart-per-mode dance run_integration.sh's start_hook_peer/
#         stop_hook_peer does, inlined here since those helpers don't exist
#         in this file. fail_policy defaults to 'open' (cfg_schema.sql), so
#         every non-reject mode below still completes the call. ────────────
# continue: normal success path -- request/response buffers built and freed.
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook1.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook1.csv \
	-m 1 -l 1 -timeout 60s -p 5084 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# oir: header-mutation plan (MODIFY_HEADER/ADD_HEADER/EXPORT_VARIABLE) -- a
# different allocation shape than plain CONTINUE.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" oir >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook2.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook2.csv \
	-m 1 -l 1 -timeout 60s -p 5085 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# reject: REJECT action short-circuits the call before it's ever dialed out.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" reject >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;0;term\n' > /tmp/mm_fs/uac_hook3.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_expect_486.xml" -inf /tmp/mm_fs/uac_hook3.csv \
	-m 1 -l 1 -timeout 60s -p 5086 >/dev/null 2>&1
sleep 2

# forward: FORWARD action re-targets the call.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" forward >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook4.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook4.csv \
	-m 1 -l 1 -timeout 60s -p 5087 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# body_part / media_tap: the two body-action shapes. body_part allocates a
# multipart channel variable per part; media_tap forces the full-media anchor
# and starts a recorder, a materially different teardown path than every other
# hook plan here (which all stay on bypass media).
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" body_part >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook4b.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook4b.csv \
	-m 1 -l 1 -timeout 60s -p 5098 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" media_tap >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
mkdir -p /tmp/mm_fs/hook/tap
printf 'SEQUENTIAL\n+911140445001;+911140445007;4000;term\n' > /tmp/mm_fs/uac_hook4c.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook4c.csv \
	-m 1 -l 1 -timeout 60s -p 5099 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# garbage: not-JSON body -- proves the parse-reject cleanup path doesn't leak
# the response buffer. fail-open lets the call continue.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" garbage >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook5.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook5.csv \
	-m 1 -l 1 -timeout 60s -p 5088 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# malformed_crlf: syntactically valid JSON whose header value tries CRLF
# injection -- same cleanup path, different malformed shape.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" malformed_crlf >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook6.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook6.csv \
	-m 1 -l 1 -timeout 60s -p 5089 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# huge: oversized response body -- exercises the response buffer's growth path.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" huge >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook7.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook7.csv \
	-m 1 -l 1 -timeout 60s -p 5090 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# hang: transport timeout (PRE_ROUTING's timeout_ms=50 from cfg_hook_extra.sql
# fires well before hook_peer's HANG_SECS=4), then enough repeat calls to trip
# the breaker (breaker_threshold=3) so the 4th call hits the breaker-open
# early return -- it skips curl and the request/response buffers entirely, a
# different code shape than a timed-out call and worth exercising on its own.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" hang >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
i=0
while [ $i -lt 4 ]; do
	printf 'SEQUENTIAL\n+911140445001;+911140445007;0;term\n' > /tmp/mm_fs/uac_hook_hang$i.csv
	sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook_hang$i.csv \
		-m 1 -l 1 -timeout 30s -p $((5091 + i)) >/dev/null 2>&1
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
	i=$((i + 1))
done
# Let the breaker recover: switch the peer back to a real CONTINUE so the
# half-open probe past breaker_cooldown_secs=3 actually succeeds and closes it.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" continue >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
sleep 4
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook_recover.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook_recover.csv \
	-m 1 -l 1 -timeout 60s -p 5095 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# Async paths: ON_RESPONSE/POST_DIAL run off the worker pool, not inline with
# call setup. Give them a longer timeout than PRE_ROUTING's 50ms so hook_peer's
# "hang" mode (4s sleep) fits inside it for the vanished-channel case below.
sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor, timeout_ms, connect_timeout_ms) VALUES ('ON_RESPONSE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT', 8000, 3000);"
sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor, timeout_ms, connect_timeout_ms) VALUES ('POST_DIAL', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT', 8000, 3000);"
$FS_CLI -x "mmtel reload" >/dev/null 2>&1; sleep 2
# Normal async success path: job malloc/free lifecycle end to end.
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_hook_async1.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook_async1.csv \
	-m 1 -l 1 -timeout 60s -p 5096 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
# Channel vanishes before the worker's response lands: the peer sleeps 4s
# (hook_peer's "hang" mode) before answering, so hang up almost immediately
# and let the eventual response race a session that's already gone --
# switch_core_session_locate() must return NULL and the job must no-op cleanly
# instead of leaking or touching freed memory.
kill "$HOOK" 2>/dev/null; sleep 1
python3 "$DIR/peer/hook_peer.py" hang >"$HOOK_LOG" 2>&1 & HOOK=$!
sleep 1
printf 'SEQUENTIAL\n+911140445001;+911140445007;500;term\n' > /tmp/mm_fs/uac_hook_async2.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_hook_async2.csv \
	-m 1 -l 1 -timeout 30s -p 5097 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
sleep 6

# Baseline restore: hooks off again so the rest of this run's scenarios
# (SP12 cluster/SRVCC/etc.) aren't routed through the peer. hook_peer.py
# itself is torn down at the bottom alongside mmtel_peer.py.
sqlite3 "$CFG_DB" "UPDATE cfg_hook SET enabled=0;"
$FS_CLI -x "mmtel reload" >/dev/null 2>&1; sleep 2

# ── SP12: one cluster-mode call + one DR-failover call ──────────────────────
printf 'SEQUENTIAL\n+911140445001;+911140445007;4000;term\n' > /tmp/mm_fs/uac_cluster.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_cluster.csv \
	-m 1 -l 1 -timeout 120s -p 5062 >/dev/null 2>&1
sleep 3
"$DIR/cluster/start_cluster.sh" stop 7000 3      # kill primary -> exercise failover -> DR
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_cluster.csv \
	-m 1 -l 1 -timeout 120s -p 5074 >/dev/null 2>&1
$FS_CLI -x "mmtel status" >/dev/null 2>&1   # second primary failure completes the >=2 threshold
sleep 3

# ── 2. Anchored call (+911140445020 is SRVCC-eligible / anchor-eligible) ────
printf 'SEQUENTIAL\n+911140445020;+911140445005;4000;term\n' > /tmp/mm_fs/uac_anchor.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_anchor.csv \
	-m 1 -l 1 -timeout 120s -p 5063 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
sleep 3
# ponytail: anchor table entries are pool-allocated and freed at pool destroy;
#           mm_anchor_evict only removes the hash reference — no leak expected here.

# ── 3. SRVCC STN-SR handover (anchor then swap) ─────────────────────────────
printf 'SEQUENTIAL\n+911140445020;+911140445005;8000;term\n' > /tmp/mm_fs/uac_srvcc.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_srvcc.csv \
	-m 1 -l 1 -timeout 120s -p 5064 >/dev/null 2>&1 &
SRVCC_UAC=$!
# Poll until the anchored call registers in the table (mirrors scenario_srvcc)
for i in $(seq 1 20); do
	$FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020" && break
	sleep 0.5
done
printf 'SEQUENTIAL\n;;0;term\n' > /tmp/mm_fs/uac_stnsr.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_srvcc_stnsr.xml" -inf /tmp/mm_fs/uac_stnsr.csv \
	-m 1 -l 1 -timeout 60s -p 5065 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
kill "$SRVCC_UAC" 2>/dev/null; wait "$SRVCC_UAC" 2>/dev/null
sleep 3

# ── SRVCC-variants: reverse SRVCC (CS->PS) handover under valgrind ──────────
printf 'SEQUENTIAL\n+911140445020;+911140445005;8000;term\n' > /tmp/mm_fs/uac_srvcc_rev.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_srvcc_rev.csv \
	-m 1 -l 1 -timeout 120s -p 5075 >/dev/null 2>&1 &
REV_UAC=$!
for i in $(seq 1 20); do
	$FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020" && break
	sleep 0.5
done
printf 'SEQUENTIAL\n;;0;term\n' > /tmp/mm_fs/uac_rstnsr.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_srvcc_reverse.xml" -inf /tmp/mm_fs/uac_rstnsr.csv \
	-m 1 -l 1 -timeout 60s -p 5076 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
kill "$REV_UAC" 2>/dev/null; wait "$REV_UAC" 2>/dev/null
sleep 3

# ── SRVCC-variants: alerting-phase SRVCC (provisional anchor) under valgrind ─
printf 'SEQUENTIAL\n+911140445099;+911140445005;8000;term\n' > /tmp/mm_fs/uac_srvcc_alert.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_srvcc_alert.csv \
	-m 1 -l 1 -timeout 120s -timeout_error -p 5077 -d 8000 >/dev/null 2>&1 &
ALERT_UAC=$!
for i in $(seq 1 20); do
	$FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "provisional" && break
	sleep 0.5
done
printf 'SEQUENTIAL\n;;0;term\n' > /tmp/mm_fs/uac_astnsr.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_srvcc_alerting.xml" -inf /tmp/mm_fs/uac_astnsr.csv \
	-m 1 -l 1 -timeout 60s -p 5078 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
kill "$ALERT_UAC" 2>/dev/null; wait "$ALERT_UAC" 2>/dev/null
sleep 3

# ── SRVCC-variants: multi-session (active+held) handover + post-handover retrieve,
#    to exercise mm_anchor_on_hold's two early-exit paths under valgrind ───────
printf 'SEQUENTIAL\n+911140445020;+911140445005;9000;term\n' > /tmp/mm_fs/uac_multi1.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_multi1.csv \
	-m 1 -l 1 -timeout 60s -p 5079 >/dev/null 2>&1 &
MULTI1=$!
printf 'SEQUENTIAL\n+911140445020;+911140445007;9000;term\n' > /tmp/mm_fs/uac_multi2.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_multi2.csv \
	-m 1 -l 1 -timeout 60s -p 5082 >/dev/null 2>&1 &
MULTI2=$!
for i in $(seq 1 20); do
	[ "$($FS_CLI -x 'mmtel anchors' 2>/dev/null | grep -c 'slot[01] ')" -ge 2 ] && break
	sleep 0.5
done
ACC0=$($FS_CLI -x "mmtel anchors" 2>/dev/null | sed -n 's/.*slot0 a=[^ ]* b=\([0-9a-f-]\{36\}\).*/\1/p' | head -1)
$FS_CLI -x "uuid_hold $ACC0" >/dev/null 2>&1
sleep 1
printf 'SEQUENTIAL\n;;0;term\n' > /tmp/mm_fs/uac_mstnsr.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_srvcc_stnsr.xml" -inf /tmp/mm_fs/uac_mstnsr.csv \
	-m 1 -l 1 -timeout 60s -p 5083 >/dev/null 2>&1
CSLEG=$($FS_CLI -x "mmtel anchors" 2>/dev/null | sed -n 's/.*slot[01] a=\([0-9a-f-]\{36\}\).*/\1/p' | head -1)
python3 -c "
import socket, time
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.connect(('127.0.0.1', 8021))
s.recv(4096)
s.send(b'auth ClueCon\n\n')
time.sleep(0.2); s.recv(4096)
uuid = '$CSLEG'
msg = ('sendevent CHANNEL_UNHOLD\nEvent-Name: CHANNEL_UNHOLD\nUnique-ID: ' + uuid + '\n\n')
s.send(msg.encode())
time.sleep(0.2); s.recv(4096)
s.close()
" 2>/dev/null
sleep 1
if ! grep -q "MM_SRVCC retrieve" /tmp/mm_fs/log/freeswitch.log 2>/dev/null; then
	echo "FAIL: post-handover retrieve never fired during the valgrind exercise"
fi
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
kill "$MULTI1" "$MULTI2" 2>/dev/null; wait "$MULTI1" "$MULTI2" 2>/dev/null
sleep 3

# ── 4. ECT blind transfer (anchor then in-dialog REFER) ─────────────────────
printf 'SEQUENTIAL\n+911140445020;+911140445007;4000;term\n' > /tmp/mm_fs/uac_ect.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_refer_blind.xml" -inf /tmp/mm_fs/uac_ect.csv \
	-m 1 -l 1 -timeout 120s -p 5066 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
sleep 3

# ── 5. Registration state + multi-device forking (SP5 paths) ────────────────────────────────
# Register two contacts for +911140445050 to exercise reg-store write and fork read paths.
$FS_CLI -x "mmtel register sip:+911140445050@ims.test contact=sip:fork_fast@ims.test expires=3600"
$FS_CLI -x "mmtel register sip:+911140445050@ims.test contact=sip:fork_slow@ims.test expires=3600"
printf 'SEQUENTIAL\n+911140445050;+911140445007;3000;term\n' > /tmp/mm_fs/uac_fork.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_fork.csv \
	-m 1 -l 1 -timeout 60s -p 5069 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# ── 6. MRFP media: an early-media barring announcement and a PRBT ringback call ─────────────
printf 'SEQUENTIAL\n0016502530000;+911140445005;0;orig\n' > /tmp/mm_fs/uac_ann.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_expect_603_ann.xml" -inf /tmp/mm_fs/uac_ann.csv \
	-m 1 -l 1 -timeout 60s -p 5067 >/dev/null 2>&1
printf 'SEQUENTIAL\n+911140445030;+911140445001;2000;term\n' > /tmp/mm_fs/uac_prbt.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_prbt.csv \
	-m 1 -l 1 -timeout 120s -p 5068 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# ── 6. SP6: exercise wildcard + LNP + ENUM under valgrind ───────────────────
redis-cli -p 6390 SET "mmtel:prof:sip:enterprise-acme@ims.test" '<simservs><call-source>csAcme</call-source></simservs>' >/dev/null
# wildcard call: 9111 -> +911190001 (in-range, no exact profile -> wildcard fallback)
$FS_CLI -x "originate loopback/9111/default &park()" >/dev/null 2>&1; sleep 6
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
# LNP dip: 09876543210 normalises to +919876543210, category=national, in LNP map -> RN +911150042042
printf 'SEQUENTIAL\n09876543210;911140445001;3000;term\n' > /tmp/mm_fs/uac_lnp.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_lnp.csv \
	-m 1 -l 1 -timeout 60s -p 5069 >/dev/null 2>&1
sleep 2
# ENUM dip: 0016502530000 -> +16502530000 -> SIP URI via ENUM table
printf 'SEQUENTIAL\n0016502530000;911140445001;3000;term\n' > /tmp/mm_fs/uac_enum.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_enum.csv \
	-m 1 -l 1 -timeout 60s -p 5070 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# ── 7. SP7: emergency (un-charged) + MPS (billed) under valgrind ─────────────
$FS_CLI -x "originate loopback/9130/default &park()" >/dev/null 2>&1; sleep 4
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
$FS_CLI -x "originate loopback/9131/default &park()" >/dev/null 2>&1; sleep 4
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2

# ── 8. SP8: STIR/SHAKEN — sign, verify, spam-reroute; mmtel reload exercises mm_stir_cfg_free ──
STIR_DIR=/tmp/mm_fs/stir
mkdir -p "$STIR_DIR"
# Generate sandbox P-256 cert chain (reuses gen_stir_fixtures logic from run_integration.sh)
openssl ecparam -name prime256v1 -genkey -noout -out "$STIR_DIR/ca.key" 2>/dev/null
openssl req -x509 -new -key "$STIR_DIR/ca.key" -sha256 -days 3650 \
    -subj "/CN=mmtel-vg-ca" -out "$STIR_DIR/ca.pem" 2>/dev/null
openssl ecparam -name prime256v1 -genkey -noout -out "$STIR_DIR/leaf.key" 2>/dev/null
openssl req -new -key "$STIR_DIR/leaf.key" -subj "/CN=mmtel-vg-leaf" \
    -out "$STIR_DIR/leaf.csr" 2>/dev/null
openssl x509 -req -in "$STIR_DIR/leaf.csr" -CA "$STIR_DIR/ca.pem" -CAkey "$STIR_DIR/ca.key" \
    -CAcreateserial -sha256 -days 3650 -out "$STIR_DIR/leaf.pem" 2>/dev/null
mkdir -p "$STIR_DIR/ca_dir"; cp "$STIR_DIR/ca.pem" "$STIR_DIR/ca_dir/"
# Sign+verify round-trip via debug API — exercises EVP sign/verify allocs under valgrind
IDH=$($FS_CLI -x "mmtel stir sign +911140445001 +911140445007" 2>/dev/null | tr -d '\r\n')
$FS_CLI -x "mmtel stir verify $IDH +911140445007" >/dev/null 2>&1
# Spam-reroute path: set a high score then invoke the term pipeline (loopback originate)
redis-cli -p 6390 SET "mmtel:spam:+911140445007" 90 >/dev/null
$FS_CLI -x "originate loopback/+911140445001/default &park()" >/dev/null 2>&1; sleep 3
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
redis-cli -p 6390 DEL "mmtel:spam:+911140445007" >/dev/null
# mmtel reload: triggers gen_destroy -> mm_stir_cfg_free, freeing EVP_PKEY/X509_STORE/X509 handles.
# This is the critical path for confirming no leaks from config-generation crypto objects.
$FS_CLI -x "mmtel reload" >/dev/null 2>&1; sleep 3

# ── 9. SP9: Roaming — exercise mm_roam classify + LBO pipeline path under valgrind ──
$FS_CLI -x "originate loopback/9170/default &park()" >/dev/null 2>&1; sleep 2; $FS_CLI -x "hupall" >/dev/null 2>&1; sleep 1

# ── 11. SP11: IM-SSF — all four DPs (setup/answer/disconnect/ss) under the leak gate ──
# +911140445002 has CFU active → triggers setup + answer + disconnect + ss(cdiv) events.
printf 'SEQUENTIAL\n+911140445002;+911140445007;2500;term\n' > /tmp/mm_fs/uac_imssf.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_imssf.csv \
	-m 1 -l 1 -timeout 120s -p 5073 >/dev/null 2>&1
$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 3

# ── 10. SP10: Lawful-intercept — IRI-only + CC-anchored intercepted calls ───
mkdir -p /tmp/mm_fs/li/iri /tmp/mm_fs/li/cc
$FS_CLI -x "mmtel li add sip:+911140445001@ims.test liid=VG1 scope=iri" >/dev/null 2>&1
printf 'SEQUENTIAL\n+911140445001;+911140445007;3000;term\n' > /tmp/mm_fs/uac_li_iri.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_li_iri.csv \
	-m 1 -l 1 -timeout 60s -timeout_error -p 5071 -d 3000 >/dev/null 2>&1
$FS_CLI -x "mmtel li remove sip:+911140445001@ims.test" >/dev/null 2>&1
$FS_CLI -x "mmtel li add sip:+911140445001@ims.test liid=VG2 scope=iri+cc" >/dev/null 2>&1
printf 'SEQUENTIAL\n+911140445001;+911140445007;4000;term\n' > /tmp/mm_fs/uac_li_cc.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac_li_cc.csv \
	-m 1 -l 1 -timeout 60s -timeout_error -p 5072 -d 4000 >/dev/null 2>&1
$FS_CLI -x "mmtel li remove sip:+911140445001@ims.test" >/dev/null 2>&1
sleep 2

# ── 12. Configuration reloads allocate a whole generation each. Twenty of them
#         under valgrind is what catches a generation pool that is no longer
#         being reclaimed. ────────────────────────────────────────────────────
i=0
while [ $i -lt 20 ]; do
	$FS_CLI -x "mmtel reload" | grep -q '+OK' || { echo "FAIL: reload $i" >&2; exit 1; }
	i=$((i + 1))
done

# Unload mod_mmtel cleanly first so mod_mmtel_shutdown -> mm_redis_shutdown (redisFree) frees
# the pooled hiredis connection buffers; otherwise a plain "shutdown now" force-kills FS before
# module shutdown and those fixed connection sds buffers show as leaked under our own frames.
$FS_CLI -x "unload mod_mmtel"; sleep 2
$FS_CLI -x "fsctl shutdown now"
wait $FS
kill "$PEER" 2>/dev/null; sleep 2; kill -9 "$PEER" 2>/dev/null; wait "$PEER" 2>/dev/null || true
kill "$HOOK" 2>/dev/null; sleep 1; kill -9 "$HOOK" 2>/dev/null; wait "$HOOK" 2>/dev/null || true
kill "$REDIS" 2>/dev/null
"$DIR/cluster/start_cluster.sh" stop 7000 3 2>/dev/null
"$DIR/cluster/start_cluster.sh" stop 7100 3 2>/dev/null
[ -f "$VG_CONF.vgsave" ] && mv "$VG_CONF.vgsave" "$VG_CONF"

OFFENDING=$(awk '
/are (definitely|indirectly) lost/ { inrec = 1; rec = $0; next }
inrec && /(at|by) 0x/ { rec = rec "\n" $0; next }
inrec { if (rec !~ /fd_dict_new|os0dup_int|gnutls/ && rec ~ /mm_config|mm_redis|mm_analysis|mm_profile|mm_resolve|mm_services|mm_charging|mm_anchor|mm_transfer|mm_reg|mm_emerg|mm_stir|mm_roam|mm_li|mm_hook|mod_mmtel|switch_hashtable_first_iter/) print rec "\n"; inrec = 0; rec = "" }
END { if (inrec && rec !~ /fd_dict_new|os0dup_int|gnutls/ && rec ~ /mm_config|mm_redis|mm_analysis|mm_profile|mm_resolve|mm_services|mm_charging|mm_anchor|mm_transfer|mm_reg|mm_emerg|mm_stir|mm_roam|mm_li|mm_hook|mod_mmtel|switch_hashtable_first_iter/) print rec }
' "$VLOG")
if [ -n "$OFFENDING" ]; then
	echo "FAIL: leaks traced to mod_mmtel frames — see $VLOG"
	echo "$OFFENDING"
	exit 1
fi
echo "PASS: no mod_mmtel leaks"
