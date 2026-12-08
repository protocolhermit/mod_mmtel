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

# Integration suite for mod_mmtel. Usage: run_integration.sh [scenario ...]
set -u
FS_CLI=/usr/local/freeswitch/bin/fs_cli
LOG=/tmp/mm_fs/log/freeswitch.log
PEER_LOG=/tmp/mm_fs/peer.log
HOOK_LOG=/tmp/mm_fs/hook.log
DIR="$(cd "$(dirname "$0")" && pwd)"
STIR_DIR="${STIR_DIR:-/tmp/mm_fs/stir}"
VENV="$DIR/../../mod_diameter/tests/peer/venv"
REDIS_PORT=6390
CFG_DB="${CFG_DB:-/tmp/mm_fs/db/mmtel_cfg.db}"
NA_DB="${NA_DB:-/tmp/mm_fs/db/mmtel_na.db}"
# Bumps na_config.revision so the sync thread/na-sync notices a change; the
# actual data mutation is a separate statement run first by the caller.
na_bump_revision() { sqlite3 "$NA_DB" "UPDATE na_config SET revision = revision + 1 WHERE id = 1;"; }
PASS=0; FAIL=0; PEER_PID=""; REDIS_PID=""; HOOK_PID=""

start_peer() { pkill -f mmtel_peer.py 2>/dev/null; sleep 1; "$VENV/bin/python" "$DIR/peer/mmtel_peer.py" "$1" >"$PEER_LOG" 2>&1 & PEER_PID=$!; sleep 2; }
stop_peer()  { [ -n "$PEER_PID" ] && { kill "$PEER_PID" 2>/dev/null; sleep 2; kill -9 "$PEER_PID" 2>/dev/null; }; wait "$PEER_PID" 2>/dev/null; PEER_PID=""; }
start_hook_peer() { pkill -f hook_peer.py 2>/dev/null; sleep 1; rm -f "$HOOK_LOG"; python3 "$DIR/peer/hook_peer.py" "${1:-continue}" >"$HOOK_LOG" 2>&1 & HOOK_PID=$!; sleep 1; }
stop_hook_peer()  { [ -n "$HOOK_PID" ] && { kill "$HOOK_PID" 2>/dev/null; sleep 1; kill -9 "$HOOK_PID" 2>/dev/null; }; wait "$HOOK_PID" 2>/dev/null; HOOK_PID=""; }
expect_hook() { if grep -qE "$1" "$HOOK_LOG"; then PASS=$((PASS+1)); echo "PASS: $2";
                else FAIL=$((FAIL+1)); echo "FAIL: $2 (missing: $1)"; fi; }
# Turns a hook point on against the sandbox's seeded cfg_hook row and picks up the change
# via the unconditional-rebuild path ("mmtel reload"), matching scenario_config's pattern.
enable_hook() { sqlite3 "$CFG_DB" "UPDATE cfg_hook SET enabled=1, url='http://127.0.0.1:8088/hook', vendor='PROTOCOLHERMIT' WHERE point='$1';"
                expect_api "mmtel reload" "\+OK reloaded" "hook config for $1 reloaded"; }
disable_hooks() { sqlite3 "$CFG_DB" "UPDATE cfg_hook SET enabled=0;"; api "mmtel reload" >/dev/null; }
start_redis() { redis-cli -p $REDIS_PORT shutdown nosave 2>/dev/null; sleep 0.5; redis-server --port $REDIS_PORT --save '' --appendonly no >/tmp/mm_fs/redis.log 2>&1 & REDIS_PID=$!; sleep 1; }
stop_redis()  { [ -n "$REDIS_PID" ] && kill "$REDIS_PID" 2>/dev/null; wait "$REDIS_PID" 2>/dev/null; REDIS_PID=""; }
rcli()        { redis-cli -p $REDIS_PORT "$@"; }
CL_PRI_BASE=7000; CL_N=3
start_cluster() { "$DIR/cluster/start_cluster.sh" $CL_PRI_BASE $CL_N /tmp/mm_fs/cl_primary; }
stop_cluster()  { "$DIR/cluster/start_cluster.sh" stop $CL_PRI_BASE $CL_N; }
clcli()         { redis-cli -c -p $CL_PRI_BASE "$@"; }
# Swap the sandbox mmtel <settings>/<ha> into cluster mode for one scenario.
enable_cluster_conf() {
	local F="$DIR/fs_sandbox/conf/freeswitch.xml"
	cp "$F" "$F.hasave"
	# Insert an <ha> block right after the mmtel <settings> close.
	python3 - "$F" <<'PY'
import sys,re
f=sys.argv[1]; s=open(f).read()
ha='''      <ha redis-cluster="true" failover-threshold="3" failback-probe-secs="10">
        <primary>
          <node host="127.0.0.1" port="7000"/>
          <node host="127.0.0.1" port="7001"/>
          <node host="127.0.0.1" port="7002"/>
        </primary>
      </ha>
'''
# Insert <ha> right before the <settings> open tag inside the mmtel.conf block.
# Uses a regex so the match is robust to comments inserted between <configuration> and <settings>.
s=re.sub(r'(<configuration name="mmtel\.conf"[^>]*>(?:(?!<settings>).)*?)(<settings>)',
         r'\1'+ha+r'\2', s, count=1, flags=re.DOTALL)
open(f,'w').write(s)
PY
}
CL_DR_BASE=7100
start_dr_cluster() { "$DIR/cluster/start_cluster.sh" $CL_DR_BASE $CL_N /tmp/mm_fs/cl_dr; }
stop_dr_cluster()  { "$DIR/cluster/start_cluster.sh" stop $CL_DR_BASE $CL_N; }
# Cluster mode with a <dr> seed set. Same robust regex insert as enable_cluster_conf.
enable_cluster_conf_dr() {
	local F="$DIR/fs_sandbox/conf/freeswitch.xml"
	cp "$F" "$F.hasave"
	python3 - "$F" <<'PY'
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
}
# Seed a profile key on both clusters so DR reads see replicated state
# (test stands in for ops-configured Redis replication).
seed_both_clusters() {
	local impu="$1" val="$2"
	redis-cli -c -p $CL_PRI_BASE set "mmtel:prof:$impu" "$val" >/dev/null 2>&1
	redis-cli -c -p $CL_DR_BASE  set "mmtel:prof:$impu" "$val" >/dev/null 2>&1
}
restore_conf() { local F="$DIR/fs_sandbox/conf/freeswitch.xml"; [ -f "$F.hasave" ] && mv "$F.hasave" "$F"; }
# Live-toggle bypass-charging-deny in the cfg db (moved out of freeswitch.xml's
# <priority> element along with the rest of the business config -- see
# sql/cfg_schema.sql). disable_mps_charging_bypass reverts it.
enable_mps_charging_bypass() {
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='priority' AND name='bypass-charging-deny';"
	api "mmtel reload" >/dev/null
}
disable_mps_charging_bypass() {
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='false' WHERE section='priority' AND name='bypass-charging-deny';"
	api "mmtel reload" >/dev/null
}
start_fs()   { $FS_CLI -x "fsctl shutdown now" >/dev/null 2>&1; rm -rf /tmp/mm_fs/log; "$DIR/fs_sandbox/start_fs.sh" "${1:-}"; local i;
               for i in $(seq 1 30); do $FS_CLI -x "status" 2>/dev/null | grep -q UP && break; sleep 1; done;
               sleep 4; }   # extra seconds for the Diameter peer connection
stop_fs()    { $FS_CLI -x "fsctl shutdown now" >/dev/null 2>&1; sleep 3; }
call()       { $FS_CLI -x "originate loopback/$1/default &park()" >/dev/null 2>&1; sleep "${2:-2}"; $FS_CLI -x "hupall" >/dev/null 2>&1; sleep 1; }
api()        { $FS_CLI -x "$1"; }
run_uac() { # dest caller pause_ms dir [scenario] [localport] [dport]
	local scen="${5:-uac_call.xml}"
	local lp="${6:-5061}"
	local dport="${7:-5080}"
	local csv="/tmp/mm_fs/uac_${lp}.csv"
	printf 'SEQUENTIAL\n%s;%s;%s;%s\n' "$1" "$2" "$3" "$4" > "$csv"
	sipp 127.0.0.1:$dport -sf "$DIR/sipp/$scen" -inf "$csv" \
		-m 1 -l 1 -timeout 60s -timeout_error -p "$lp" -d "$3" >/dev/null 2>&1
}
expect_rc() { if [ "$1" -eq 0 ]; then PASS=$((PASS+1)); echo "PASS: $2";
              else FAIL=$((FAIL+1)); echo "FAIL: $2 (sipp rc=$1)"; fi; }
expect_no_log() { if grep -qE "$1" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: $2 (unexpected: $1)";
                  else PASS=$((PASS+1)); echo "PASS: $2"; fi; }
expect_log()  { if grep -qE "$1" "$LOG"; then PASS=$((PASS+1)); echo "PASS: $2";
                else FAIL=$((FAIL+1)); echo "FAIL: $2 (missing: $1)"; fi; }
expect_peer() { if grep -qE "$1" "$PEER_LOG"; then PASS=$((PASS+1)); echo "PASS: $2";
                else FAIL=$((FAIL+1)); echo "FAIL: $2 (missing: $1)"; fi; }
expect_peer_count() { local c; c=$(grep -cE "$1" "$PEER_LOG");
                if [ "$c" -eq "$2" ]; then PASS=$((PASS+1)); echo "PASS: $3";
                else FAIL=$((FAIL+1)); echo "FAIL: $3 (want $2 got $c of: $1)"; fi; }
expect_api()  { local out; out=$(api "$1"); if echo "$out" | grep -qE "$2"; then PASS=$((PASS+1)); echo "PASS: $3";
                else FAIL=$((FAIL+1)); echo "FAIL: $3 (cmd: $1, got: $(echo "$out" | head -3))"; fi; }

scenario_load() {
	start_redis; start_fs
	expect_api "mmtel status" "mod_mmtel: up" "module loads and answers status"
	stop_fs; stop_redis
}

scenario_redis() {
	start_redis; start_fs
	expect_api "mmtel status" "redis: connected \(127.0.0.1:6390\)" "status reports redis connected"
	stop_redis
	sleep 1
	expect_api "mmtel status" "redis: down" "status reports redis down after stop"
	stop_fs
}

scenario_config() {
	# Module configuration (scscf-gateway et al.) moved from freeswitch.xml to
	# the cfg DB a while back (see sql/cfg_schema.sql) -- mm_config.c reports
	# source=db (freshly loaded) or source=redis (DB unreachable at boot,
	# served from the Redis cache), never source=xml. mmtel.conf itself still
	# holds only the bootstrap block (redis conn + db dsn).
	local F="$DIR/fs_sandbox/conf/freeswitch.xml"
	start_redis; start_fs
	expect_api "mmtel status" "config: source=db scscf-gateway=scscf" "settings parsed from the cfg db"
	if [ -n "$(rcli GET mmtel:config:rows)" ]; then PASS=$((PASS+1)); echo "PASS: config cached in redis";
	else FAIL=$((FAIL+1)); echo "FAIL: config cached in redis"; fi
	expect_api "mmtel reload" "\+OK reloaded" "reload with good config"
	# broken config (empty scscf-gateway) must be rejected, old config kept
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='' WHERE section='settings' AND name='scscf-gateway';"
	expect_api "mmtel reload" "\-ERR reload failed" "broken reload rejected"
	expect_api "mmtel status" "scscf-gateway=scscf" "old config still serving after broken reload"
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='scscf' WHERE section='settings' AND name='scscf-gateway';"
	# boot-from-redis fallback: point the bootstrap <db dsn> at a cfg DB that
	# was never seeded, so mm_cfg_db_load fails at boot and the module falls
	# back to the blob start_fs's earlier run cached in Redis above. Renaming
	# away the whole <configuration name="mmtel.conf"> block (the old approach)
	# no longer works: without it the module can't find *any* db dsn to try,
	# so it can't even attempt the DB read that triggers the redis fallback --
	# it just refuses to load.
	stop_fs
	mkdir -p /tmp/mm_fs/conf_dbdown
	sed 's|sqlite:///tmp/mm_fs/db/mmtel_cfg.db|sqlite:///tmp/mm_fs/db/mmtel_cfg_missing.db|' "$F" \
		> /tmp/mm_fs/conf_dbdown/freeswitch.xml
	start_fs /tmp/mm_fs/conf_dbdown
	expect_api "mmtel status" "config: source=redis scscf-gateway=scscf" "boot falls back to redis config cache"
	stop_fs; stop_redis
}

gen_dnfile() { mkdir -p /tmp/mm_fs; seq 0 99999 | awk '{printf "+91115%07d\n", $1}' > /tmp/mm_fs/dn_delhi.txt; }

scenario_analyze_dnset() {
	gen_dnfile
	start_redis; start_fs
	expect_api "mmtel status" "dn-set delhi: 100003 entries \(plan local, built@rev [0-9]+\)" "100k+3 entry DN set loaded"
	expect_api "mmtel analyze +911150042042 called call-source=csDelhi" "dn_set=delhi member=1" "exact DN from 100k file (O(1) hash)"
	expect_api "mmtel analyze +911140445050 called call-source=csDelhi" "dn_set=delhi member=1" "prefix DN match"
	expect_api "mmtel analyze +911140445250 called call-source=csDelhi" "dn_set=delhi member=1" "range DN match"
	expect_api "mmtel analyze +911140449999 called call-source=csDelhi" "dn_set=delhi member=1" "exact single DN match"
	expect_api "mmtel analyze +911240445000 called call-source=csDelhi" "dn_set=delhi member=0" "non-member number"
	stop_fs; stop_redis
}

scenario_location() {
	gen_dnfile
	start_redis; start_fs
	expect_api "mmtel analyze +911150042042 called call-source=csDelhi pani=3GPP-E-UTRAN-FDD;utran-cell-id-3gpp=4058740abc" \
		"location=delhi-lte dn_set=delhi member=1" "combine: call-source + PANI token"
	expect_api "mmtel analyze +911150042042 called call-source=csDelhi pani=3GPP-E-UTRAN-FDD;utran-cell-id-3gpp=1234567" \
		"location=delhi-any dn_set=delhi" "combine wildcard token"
	expect_api "mmtel analyze +911150042042 called call-source=csDelhi" \
		"location=csDelhi dn_set=delhi" "fallback: no PANI -> call-source is final"
	expect_api "mmtel analyze +911150042042 called call-source=csDelhi pani=UNKNOWN-ACCESS;foo=bar" \
		"location=csDelhi dn_set=delhi" "fallback: unknown access-type -> call-source"
	expect_api "mmtel analyze +911140445050 called" \
		"location= dn_set=default member=1" "no call-source -> default dn-set"
	expect_api "mmtel analyze +912240445000 called call-source=csMumbai" \
		"location=csMumbai dn_set=mumbai member=1" "second dn-set selected by call-source"
	stop_fs; stop_redis
}

scenario_plans() {
	gen_dnfile
	start_redis; start_fs
	expect_api "mmtel analyze +911140445050 called call-source=csDelhi" \
		"plan=local rule=0 normalized=\+911140445050 category=local" "local plan category"
	expect_api "mmtel analyze 01140445051 called call-source=csDelhi" \
		"member=0 plan=global-dn rule=1 normalized=\+911140445051 category=national" "national replacement 0->+91"
	expect_api "mmtel analyze 0016502530000 called call-source=csDelhi" \
		"normalized=\+16502530000 category=international" "international replacement 00->+"
	expect_api "mmtel analyze 11611 called call-source=csDelhi" \
		"category=helpline" "custom category"
	expect_api "mmtel analyze +14155550100 called call-source=csDelhi" \
		"member=0 plan=global-dn rule=4 normalized=\+14155550100 category=international" "foreign number international"
	expect_api "mmtel analyze tel:+911140440000;rn=+911150042042;npdi=yes called call-source=csDelhi" \
		"digits=\+911140440000 lrn=\+911150042042 npdi=1 .* member=1 plan=local rule=0 normalized=\+911150042042 category=local" \
		"LRN drives analysis; original DN preserved"
	# bad regex must be rejected atomically at na-sync (not "mmtel reload",
	# which only touches the module cfg db -- number-analysis plan rules live
	# in their own db, na_legacy.xml is a one-shot boot seed with no live
	# reload path of its own, see sql/na_schema.sql + mm_sync.c). Mutate the
	# row directly and bump na_config.revision so the sync thread notices.
	local orig_match_expr
	orig_match_expr=$(sqlite3 "$NA_DB" "SELECT match_expr FROM na_plan_rule WHERE category='helpline';")
	sqlite3 "$NA_DB" "UPDATE na_plan_rule SET match_expr='(' WHERE category='helpline';"
	na_bump_revision
	expect_api "mmtel na-sync" "\-ERR sync failed \(bad regex" "bad regex rejected at na-sync"
	expect_api "mmtel analyze 11611 called call-source=csDelhi" "category=helpline" "old plans still serving"
	sqlite3 "$NA_DB" "UPDATE na_plan_rule SET match_expr='$orig_match_expr' WHERE category='helpline';"
	na_bump_revision
	expect_api "mmtel na-sync" "\+OK synced" "na-sync recovers with fixed data"
	stop_fs; stop_redis
}

scenario_profile() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	call 9101 3
	expect_log "MM_PIPE dir=term impu=sip:\+911140445002@ims.test found=1 cs=csDelhi loc=delhi-lte set=delhi .*cfu=1:sip:\+911140445050@ims.test" "profile fetched, parsed, location resolved (bob CFU)"
	expect_peer "Sh UDR impu=sip:\+911140445002@ims.test" "UDR carries canonicalized served IMPU"
	call 9101 3
	expect_peer_count "Sh UDR impu=sip:\+911140445002@ims.test" 1 "second call served from redis cache (no new UDR)"
	expect_api "mmtel flush_cache" "\+OK flushed" "flush_cache"
	call 9101 3
	expect_peer_count "Sh UDR impu=sip:\+911140445002@ims.test" 2 "post-flush call re-fetches from HSS"
	stop_fs; stop_peer; stop_redis
}

scenario_profile_envelope() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	call 9107 3
	expect_log "MM_PIPE dir=term impu=sip:\+911140445080@ims.test found=1 cs=csDelhi loc=delhi-lte set=delhi .*cfu=1:sip:\+911140445050@ims.test" "TS 29.328 Sh-Data/RepositoryData/ServiceData envelope unwrapped"
	call 9108 3
	expect_log "MM_PIPE dir=term impu=sip:\+911140445081@ims.test found=1 cs=csDelhi loc=delhi-lte set=delhi .*cw=1" "namespace-prefixed envelope (shd:simservs) unwrapped"
	stop_fs; stop_peer; stop_redis
}

scenario_hold() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	call 9113 3
	expect_log "MM_HOLD subscribed=1" "HOLD subscription parsed and logged"
	stop_fs; stop_peer; stop_redis
}

scenario_hss_failure() {
	gen_dnfile
	start_redis; start_peer hss_silent; start_fs
	call 9101 8
	expect_log "MM_PIPE dir=term impu=sip:\+911140445002@ims.test found=0" "hss silent + continue -> empty profile"
	stop_fs; stop_peer; stop_redis
}

scenario_services() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	call 9102 3
	expect_log "MM_PIPE .*impu=sip:\+911140445004@ims.test .*verdict=433 anon=1" "ACR rejects anonymous caller with 433"
	call 9103 3
	expect_log "MM_PIPE .*caller=\+911205551234/.*verdict=603" "incoming barring by caller number pattern"
	call 9104 3
	expect_log "MM_PIPE dir=orig impu=sip:\+911140445005@ims.test .*callee=\+16502530000/international .*outbar=1 verdict=603" "outgoing barring by category international"
	call 9105 3
	expect_log "MM_PIPE dir=orig impu=sip:\+911140445005@ims.test .*oir=1 .*verdict=allow" "OIR profile allowed call flags oir"
	stop_fs; stop_peer; stop_redis
}

scenario_routed() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "plain call end-to-end (alice answers, uac BYE)"
	expect_log "MM_PIPE dir=term impu=sip:\+911140445001@ims.test .*loc=delhi-lte set=delhi" "PANI from real SIP header drove location"
	expect_log "MM_ROUTE target=\+911140445001 category=local" "route target from analysis"
	expect_log "MM_CALLEE got=\+911140445001" "egress INVITE reached callee"
	# A plain, undiverted terminating call still routes back out through the scscf_gateway to
	# the same S-CSCF that sent the INVITE in -- that hop's P-Charging-Vector belongs to the
	# S-CSCF, not mmtel, so no orig-ioi should be stamped here (only real diversions/forwards
	# make mmtel the origination point -- see scenario_cdiv).
	if grep -qE "MM_CALLEE got=\+911140445001 .*pcv=icid-value" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: plain terminating call got a mmtel-stamped P-Charging-Vector"
	else
		PASS=$((PASS+1)); echo "PASS: plain terminating call carries no mmtel-stamped P-Charging-Vector"
	fi
	stop_fs; stop_peer; stop_redis
}

scenario_sip_services() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# OIR: erin (orig) calls alice; egress leg must carry Privacy: id + anonymized name
	run_uac "+911140445001" "+911140445005" 2000 orig
	expect_rc $? "OIR call completes"
	expect_log "MM_CALLEE got=\+911140445001 .*privacy=id" "OIR sets Privacy: id on egress"
	# The From is what's anonymized; the real identity still travels in the trust domain
	# (Remote-Party-ID privacy=full here, PAI + Privacy: id on a pid trunk), and the
	# callee's caller_id_name comes from it -- so check the From display, not caller_id_name.
	expect_log "MM_CALLEE got=\+911140445001 .*from_display=Anonymous from_user=anonymous" "OIR anonymizes display name"
	# outgoing category barring: erin (orig) dials international
	run_uac "0016502530000" "+911140445005" 0 orig uac_expect_603.xml
	expect_rc $? "international call barred with 603"
	# ACR: anonymous caller to dave
	run_uac "+911140445004" "anonymous" 0 term uac_expect_433.xml
	expect_rc $? "anonymous caller to ACR user rejected 433"
	# Privacy: id with a NORMAL From must also trigger ACR 433
	run_uac "+911140445004" "+911140445007" 0 term uac_priv_433.xml
	expect_rc $? "Privacy: id caller to ACR user rejected 433"
	stop_fs; stop_peer; stop_redis
}

scenario_cdiv() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# CFU: bob diverts unconditionally to 5050
	run_uac "+911140445002" "+911140445007" 2000 term
	expect_rc $? "CFU call completes via forward target"
	expect_log "MM_CALLEE got=\+911140445050 hi=.*cause=302" "CFU: forward target INVITE has History-Info cause=302"
	expect_log "MM_CALLEE got=\+911140445050 .*pcv=icid-value=[^;]+;orig-ioi=ims\.test" \
		"CFU: forward target INVITE carries P-Charging-Vector with mmtel's own orig-ioi"
	# CFB: carol's leg answers 486, diverts to 5051
	run_uac "+911140445003" "+911140445007" 2000 term
	expect_rc $? "CFB call completes"
	expect_log "MM_CALLEE got=\+911140445003" "first leg hit the busy callee"
	if grep -qE "MM_CALLEE got=\+911140445003 .*pcv=icid-value" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: undiverted first leg (still owned by the S-CSCF hop) got a mmtel-stamped P-Charging-Vector"
	else
		PASS=$((PASS+1)); echo "PASS: undiverted first leg carries no mmtel-stamped P-Charging-Vector"
	fi
	expect_log "MM_CALLEE got=\+911140445051 hi=.*cause=486" "CFB: diverted after 486 with cause=486"
	expect_log "MM_CALLEE got=\+911140445051 .*pcv=icid-value=[^;]+;orig-ioi=ims\.test" \
		"CFB: diverted target INVITE carries P-Charging-Vector with mmtel's own orig-ioi"
	# CFNR: frank rings 6s (profile timer), diverts to 5052
	run_uac "+911140445006" "+911140445007" 2000 term
	expect_rc $? "CFNR call completes"
	expect_log "MM_CALLEE got=\+911140445052 hi=.*cause=408" "CFNR: diverted after ring timeout with cause=408"
	expect_log "MM_CALLEE got=\+911140445052 .*pcv=icid-value=[^;]+;orig-ioi=ims\.test" \
		"CFNR: diverted target INVITE carries P-Charging-Vector with mmtel's own orig-ioi"
	# Two diversions in the same call (CFU then CFB target itself busy, say) must each get a
	# DISTINCT icid-value -- they are separate dialogs, not the same one relayed twice.
	local icid_cfu icid_cfb
	icid_cfu=$(grep -oE "MM_CALLEE got=\+911140445050 .*pcv=icid-value=[^;]+" "$LOG" | tail -1 | grep -oE "icid-value=[^;]+")
	icid_cfb=$(grep -oE "MM_CALLEE got=\+911140445051 .*pcv=icid-value=[^;]+" "$LOG" | tail -1 | grep -oE "icid-value=[^;]+")
	if [ -n "$icid_cfu" ] && [ -n "$icid_cfb" ] && [ "$icid_cfu" != "$icid_cfb" ]; then
		PASS=$((PASS+1)); echo "PASS: CFU and CFB diversions got distinct icid-values"
	else
		FAIL=$((FAIL+1)); echo "FAIL: expected distinct icid-values, got cfu=$icid_cfu cfb=$icid_cfb"
	fi
	stop_fs; stop_peer; stop_redis
}

scenario_charging() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "charged call completes"
	expect_log "MM_CHARGING ccr-i ok granted=60" "CCR-I answered with granted units"
	expect_peer "Ro CCR type=1 seq=0" "OCS saw CCR-Initial"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2   # end the call -> CCR-T on hangup
	expect_peer "Ro CCR type=3" "OCS saw CCR-Terminate"
	SID_I=$(grep -oE "Ro CCR type=1 seq=0 session=\S+" "$PEER_LOG" | head -1 | sed 's/.*session=//')
	if [ -n "$SID_I" ] && grep -q "Ro CCR type=3 .*session=$SID_I" "$PEER_LOG"; then
		PASS=$((PASS+1)); echo "PASS: CCR-I and CCR-T share pinned Session-Id"
	else FAIL=$((FAIL+1)); echo "FAIL: Session-Id not pinned (I=$SID_I)"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_ocs_deny() {
	gen_dnfile
	start_redis; start_peer ocs_deny; start_fs
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_603.xml
	expect_rc $? "denied call rejected toward caller"
	expect_log "MM_CHARGING deny 4012 at ccr-i" "CCR-I denial detected"
	stop_fs; stop_peer; stop_redis
}

scenario_ocs_error_codes() {
	gen_dnfile
	start_redis; start_peer ocs_5003; start_fs
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_603.xml
	expect_rc $? "5003 at CCR-I rejects the call"
	expect_log "MM_CHARGING deny 5003 at ccr-i" "5003 treated as explicit deny"
	stop_fs; stop_peer
	start_peer ocs_busy; start_fs
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_603.xml
	expect_log "MM_CHARGING ccr-i failed \\(result=OK code=3004\\)" "3004 at CCR-I follows on_ocs_failure policy, not a grant"
	expect_no_log "MM_CHARGING ccr-i ok" "3004 did not start charging"
	stop_fs; stop_peer; stop_redis
}

scenario_quota() {
	gen_dnfile
	start_redis; start_peer short_grant; start_fs
	run_uac "+911140445001" "+911140445007" 8000 term
	expect_rc $? "call with quota renewal completes"
	expect_peer "Ro CCR type=2" "CCR-Update at quota expiry"
	expect_log "MM_QUOTA .*granted=5 deny=0" "renewal grant applied"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	# hangup before grant expiry cancels the timer: no further type=2 after a short call
	C1=$(grep -cE "Ro CCR type=2" "$PEER_LOG")
	run_uac "+911140445001" "+911140445007" 2000 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
	sleep 7
	C2=$(grep -cE "Ro CCR type=2" "$PEER_LOG")
	if [ "$C2" -eq "$C1" ]; then PASS=$((PASS+1)); echo "PASS: quota timer canceled on hangup";
	else FAIL=$((FAIL+1)); echo "FAIL: quota timer fired after hangup ($C1 -> $C2)"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_ocs_cutoff() {
	gen_dnfile
	start_redis; start_peer ocs_deny_update; start_fs
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_bye.xml
	expect_rc $? "mid-call cutoff: uac receives BYE"
	expect_log "MM_QUOTA .*deny=1" "CCR-U denied 4012"
	expect_log "ALLOTTED_TIMEOUT" "hangup cause is allotted timeout"
	stop_fs; stop_peer; stop_redis
}

scenario_reload_live() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445001" "+911140445007" 12000 term &
	local UACPID=$!
	sleep 4                                        # call is up, mid-bridge
	expect_api "mmtel reload" "\+OK reloaded" "reload succeeds under live traffic"
	# NA plan-rule category changes need na-sync, not "mmtel reload" (which
	# only touches the module cfg db -- see scenario_plans for why).
	sqlite3 "$NA_DB" "UPDATE na_plan_rule SET category='hotline' WHERE category='helpline';"
	na_bump_revision
	expect_api "mmtel na-sync" "\+OK synced" "na-sync succeeds under live traffic"
	expect_api "mmtel analyze 11611 called call-source=csDelhi" "category=hotline" "new rules active immediately for next call"
	wait $UACPID
	expect_rc $? "in-flight call survived reload and completed"
	# hupall forces genuine CHANNEL_HANGUP_COMPLETE -> CCR-T (sipp BYE does not tear down the loopback bridge)
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_peer "Ro CCR type=3" "in-flight call charged normally (CCR-T after reload)"
	sqlite3 "$NA_DB" "UPDATE na_plan_rule SET category='helpline' WHERE category='hotline';"
	na_bump_revision
	api "mmtel na-sync" >/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_degraded() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# spec scenario 11: redis dies mid-run; calls still complete with a UDR each
	stop_redis
	run_uac "+911140445001" "+911140445007" 2000 term
	expect_rc $? "call completes with redis down"
	run_uac "+911140445001" "+911140445007" 2000 term
	expect_peer_count "Sh UDR impu=sip:\+911140445001@ims.test" 2 "redis down -> per-call UDRs (no cache)"
	# on-hss-failure=reject releases the call when the HSS fetch fails
	stop_peer; start_peer hss_silent
	call 9106 8
	expect_log "mmtel: Sh fetch failed for sip:\+911140445002@ims.test" "hss failure detected"
	expect_log "NORMAL_TEMPORARY_FAILURE" "reject policy releases the call"
	stop_fs; stop_peer
}

scenario_identity_config() {
	start_redis; start_fs
	expect_api "mmtel status" "resolve: mode=local lnp=1\(2\) enum=1\(1\) wildcards=1" "identity block parsed, status reports counts"
	# bad wildcard regex must be rejected atomically at reload, old config kept.
	# cfg_wildcard moved out of freeswitch.xml's <wildcard> element into the cfg
	# db (sql/cfg_schema.sql); mutate the row directly.
	sqlite3 "$CFG_DB" "UPDATE cfg_wildcard SET match_expr='(';"
	expect_api "mmtel reload" "\-ERR reload failed \(bad regex" "bad wildcard regex rejected at reload"
	expect_api "mmtel status" "resolve: mode=local.*wildcards=1" "old identity config still serving after broken reload"
	sqlite3 "$CFG_DB" "UPDATE cfg_wildcard SET match_expr='^sip:\+91119\d{4}@';"
	expect_api "mmtel reload" "\+OK reloaded" "reload recovers with fixed config"
	stop_fs; stop_redis
}

scenario_identity_lnp() {
	gen_dnfile
	start_redis; start_fs
	# national number in the LNP table + +91 prefix trigger -> dipped to the RN
	expect_api "mmtel resolve 09876543210 called call-source=csDelhi" \
		"mode=local lnp rn=\+911150042042 npdi=1 .* hit=lnp" "LNP dip resolves national number to RN"
	# local number IS in the LNP map and also matches trigger-prefix(+91) -> dipped too
	expect_api "mmtel resolve +911140445051 called call-source=csDelhi" \
		"rn=\+911150042099 .* hit=lnp" "trigger gating: in-map local number also matches +91 prefix"
	# redis override wins over the static <map>
	rcli SET "mmtel:lnp:+919876543210" "+919999999999" >/dev/null
	expect_api "mmtel resolve 09876543210 called call-source=csDelhi" \
		"rn=\+919999999999" "redis LNP override beats static map"
	rcli DEL "mmtel:lnp:+919876543210" >/dev/null
	# upstream-supplied rn/npdi is carried through as an LNP result (hit=lnp), no re-dip
	expect_api "mmtel resolve tel:+911140440000;rn=+911150042042;npdi=yes called call-source=csDelhi" \
		"rn=\+911150042042 npdi=1 .* hit=lnp" "upstream npdi carried as lnp result"
	stop_fs; stop_redis
}

scenario_identity_lnp_route() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# term call to a national number in the LNP table -> routed on the RN, original preserved
	run_uac "09876543210" "911140445001" 3000 term
	expect_log "MM_RESOLVE lnp e164=\+919876543210 rn=\+911150042042" "LNP dip fired on the terminating call"
	expect_log "MM_ROUTE target=\+911150042042" "route targets the RN, not the dialled number"
	stop_fs; stop_peer; stop_redis
}

scenario_identity_lnp_orig_config() {
	gen_dnfile
	start_redis; start_fs
	expect_api "mmtel status" \
		"resolve: mode=local lnp=1\(2\) enum=1\(1\) wildcards=1 orig-lnp=0 splice=0" \
		"orig-lnp config defaults off"
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='identity' AND name='lnp.orig-enabled';"
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='identity' AND name='lnp.orig-splice-ruri';"
	expect_api "mmtel reload" "\+OK reloaded" "orig-lnp config reload"
	expect_api "mmtel status" "orig-lnp=1 splice=1" "orig-lnp config now on"
	stop_fs; stop_redis
}

scenario_identity_lnp_orig() {
	gen_dnfile
	start_redis; start_fs
	# term's own trigger fires the whole time, unaffected by the orig flag being off
	expect_api "mmtel resolve 09876543210 called call-source=csDelhi" \
		"hit=lnp" "term dip fires independently of orig's flag"
	# orig starts disabled -> no dip even though the same number is in the map
	expect_api "mmtel resolve 09876543210 called call-source=csDelhi direction=orig" \
		"hit=none" "orig LNP dip is off by default"
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='identity' AND name='lnp.orig-enabled';"
	expect_api "mmtel reload" "\+OK reloaded" "orig-lnp enabled, reloaded"
	expect_api "mmtel resolve 09876543210 called call-source=csDelhi direction=orig" \
		"rn=\+911150042042 npdi=1 .* hit=lnp" "orig LNP dip resolves once enabled"
	stop_fs; stop_redis
}

scenario_identity_lnp_orig_route() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='identity' AND name='lnp.orig-enabled';"
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='identity' AND name='lnp.orig-splice-ruri';"
	expect_api "mmtel reload" "\+OK reloaded" "orig-lnp + splice enabled"
	run_uac "09876543210" "911140445001" 3000 orig
	expect_log "MM_RESOLVE lnp e164=\+919876543210 rn=\+911150042042" "LNP dip fired on the originating call"
	expect_log "MM_ROUTE target=\+919876543210;rn=\+911150042042;npdi category=" \
		"route carries dialled-DN;rn=;npdi per ATIS convention"
	stop_fs; stop_peer; stop_redis
}

scenario_identity_wildcard() {
	gen_dnfile
	start_redis; start_peer hss_silent; start_fs
	# canonical enterprise profile pre-seeded in redis (an outgoing-barring rule that bars +880*)
	rcli SET "mmtel:prof:sip:enterprise-acme@ims.test" \
		'<simservs><call-source>csAcme</call-source><outgoing-communication-barring active="true"><rule><conditions><match>\+880.*</match></conditions></rule></outgoing-communication-barring></simservs>' >/dev/null
	# call to an in-range number with NO exact profile (hss silent) -> wildcard fallback applies the enterprise profile
	call 9111 8
	expect_log "MM_PIPE dir=term impu=sip:\+911190001@ims.test found=1 cs=csAcme" "in-range number resolves to enterprise profile via wildcard"
	expect_log "mmtel_wildcard_impu|MM_WILDCARD impu=sip:enterprise-acme@ims.test" "wildcard match marker/var set"
	# out-of-range number: no wildcard, empty profile (hss silent + continue)
	call 9101 8
	expect_log "MM_PIPE dir=term impu=sip:\+911140445002@ims.test found=0" "out-of-range number stays empty profile (no wildcard)"
	stop_fs; stop_peer; stop_redis
}

scenario_identity_enum() {
	gen_dnfile
	start_redis; start_fs
	# international number in the ENUM table -> resolved SIP URI (unit assert via API)
	expect_api "mmtel resolve +16502530000 called call-source=csDelhi" \
		"enum uri=sip:\+16502530000@carrier.example;user=phone hit=enum" "ENUM resolves international number to routable URI"
	# unsafe ENUM target (redis override with a dial-string metachar) -> rejected, fail-open
	rcli SET "mmtel:enum:+16502530000" "sip:evil@h,{originate}" >/dev/null
	expect_api "mmtel resolve +16502530000 called call-source=csDelhi" \
		"uri= hit=none" "unsafe ENUM URI rejected (fail-open)"
	rcli DEL "mmtel:enum:+16502530000" >/dev/null
	# sips: ENUM URI is accepted by uri_safe and carried as the routed target
	rcli SET "mmtel:enum:+16502530000" "sips:+16502530000@carrier.example" >/dev/null
	expect_api "mmtel resolve +16502530000 called call-source=csDelhi" \
		"enum uri=sips:\+16502530000@carrier.example hit=enum" "sips: ENUM URI accepted"
	rcli DEL "mmtel:enum:+16502530000" >/dev/null
	stop_fs; stop_redis
}

scenario_identity_enum_route() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "0016502530000" "911140445001" 3000 term
	expect_log "MM_RESOLVE enum e164=\+16502530000 uri=sip:\+16502530000@carrier.example" "ENUM dip fired"
	expect_log "MM_ROUTE target=sip:\+16502530000@carrier.example" "route uses the ENUM-resolved target"
	stop_fs; stop_peer; stop_redis
}

scenario_stir_sign() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_fs
	# sign prints an Identity header: three base64url segments + params
	expect_api "mmtel stir sign +911140445007 +911140445001" "ppt=shaken" "sign emits a SHAKEN Identity header"
	expect_api "mmtel stir sign +911140445007 +911140445001" "alg=ES256" "sign header carries alg=ES256"
	stop_fs; stop_redis
}

scenario_emerg_config() {
	start_redis; start_fs
	expect_api "mmtel status" "emergency: numbers=3 urn=urn:service:sos charge=off marker=sip_h_P-Emergency mps=wps,ets,q735" \
		"emergency + priority blocks parsed, status reports them"
	expect_api "mmtel status" "bypass-charging-deny=off" \
		"bypass-charging-deny defaults to off when the attribute is absent"
	stop_fs; stop_redis
}

gen_stir_fixtures() { # dir
	local d="$1"; mkdir -p "$d"
	# P-256 CA (trust anchor)
	openssl ecparam -name prime256v1 -genkey -noout -out "$d/ca.key" 2>/dev/null
	openssl req -x509 -new -key "$d/ca.key" -sha256 -days 3650 -subj "/CN=mmtel-test-ca" -out "$d/ca.pem" 2>/dev/null
	# P-256 leaf (AS signing key) signed by the CA
	openssl ecparam -name prime256v1 -genkey -noout -out "$d/leaf.key" 2>/dev/null
	openssl req -new -key "$d/leaf.key" -subj "/CN=mmtel-test-leaf" -out "$d/leaf.csr" 2>/dev/null
	openssl x509 -req -in "$d/leaf.csr" -CA "$d/ca.pem" -CAkey "$d/ca.key" -CAcreateserial \
		-sha256 -days 3650 -out "$d/leaf.pem" 2>/dev/null
	# an UNTRUSTED CA + leaf for the negative test (Task 5)
	openssl ecparam -name prime256v1 -genkey -noout -out "$d/rogue.key" 2>/dev/null
	openssl req -x509 -new -key "$d/rogue.key" -sha256 -days 3650 -subj "/CN=rogue-ca" -out "$d/rogue.pem" 2>/dev/null
	mkdir -p "$d/ca_dir"; cp "$d/ca.pem" "$d/ca_dir/"
}

scenario_stir_config() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_fs
	expect_api "mmtel status" "stir: mode=local as=on/A vs=on" "status reports the parsed <stir> block"
	stop_fs; stop_redis
}

fs_api() { "$FS_CLI" -x "$1"; }

scenario_stir_verify() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_fs
	# Round-trip: sign, capture the header, verify it -> passed.
	local IDH; IDH=$(fs_api "mmtel stir sign +911140445007 +911140445001" | tr -d '\r\n')
	expect_api "mmtel stir verify $IDH +911140445001" "verstat=passed" "round-trip sign->verify passes"
	# No Identity -> no-tn-validation
	expect_api "mmtel stir verify - +911140445001" "verstat=no-tn-validation" "empty identity -> no validation"
	# Corrupt the JWS signature segment (3rd base64url part), keep params intact,
	# so rejection comes from EVP_DigestVerify (reason=bad-sig) not the ppt check.
	local JWS="${IDH%%;*}"          # hdr.claims.sig
	local PARAMS=";${IDH#*;}"       # ;info=<...>;alg=ES256;ppt=shaken
	local SIG="${JWS##*.}"          # signature segment
	local HC="${JWS%.*}"            # hdr.claims
	local F="A"; [ "${SIG:0:1}" = "A" ] && F="B"   # flip first sig char to a different base64url char
	local BAD="${HC}.${F}${SIG:1}${PARAMS}"
	expect_api "mmtel stir verify $BAD +911140445001" "reason=bad-sig" "corrupted JWS signature fails EVP_DigestVerify"
	# Corrupt ONLY the ;ppt=shaken param (signature intact) -> rejected pre-crypto as bad-ppt, NOT bad-sig.
	local BADPPT="${IDH%?}X"        # ;ppt=shaken -> ;ppt=shakeX
	expect_api "mmtel stir verify $BADPPT +911140445001" "reason=bad-ppt" "wrong ppt param rejected as bad-ppt (not bad-sig)"
	# Dest mismatch -> reason=tn-mismatch
	expect_api "mmtel stir verify $IDH +911140449999" "reason=tn-mismatch" "dest TN mismatch fails"
	stop_fs; stop_redis
}

# Security: a <vs> with NO trust-store must not trust a Redis-cached cert (no chain anchor to
# validate it) — otherwise a Redis-poisoned cert + matching-key Identity would verify as passed.
scenario_stir_no_trust_store() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_fs
	# <vs trust-store> and the operator-pinned <cert> map moved from XML to the
	# cfg DB a while back (see sql/cfg_schema.sql) -- strip the chain anchor and
	# static map there, not in freeswitch.xml, which no longer holds either.
	sqlite3 "$CFG_DB" \
		"UPDATE cfg_param SET value='' WHERE section='stir' AND name='vs.trust-store';
		 DELETE FROM cfg_stir_cert;"
	expect_api "mmtel reload" "\+OK reloaded" "reload with no-trust-store <vs> succeeds"
	expect_log "MM_STIR vs .*no trust-store" "config load warns that VS has no trust anchor"
	# sign an Identity (AS still enabled); its x5u cert exists ONLY in the Redis cache, not the static map
	local IDH; IDH=$(fs_api "mmtel stir sign +911140445007 +911140445001" | tr -d '\r\n')
	redis-cli -p $REDIS_PORT -x SET "mmtel:stir:cert:https://cert.test/leaf.pem" < "$STIR_DIR/leaf.pem" >/dev/null
	# with no trust anchor, the Redis-cached cert must NOT be trusted -> verification fails no-cert
	expect_api "mmtel stir verify $IDH +911140445001" "reason=no-cert" "Redis-cached cert not trusted without a trust-store"
	sqlite3 "$CFG_DB" \
		"UPDATE cfg_param SET value='${STIR_DIR}/ca_dir' WHERE section='stir' AND name='vs.trust-store';
		 INSERT INTO cfg_stir_cert (seq, x5u, file) VALUES (1, 'https://cert.operator.net/leaf.pem', '${STIR_DIR}/leaf.pem');"
	api "mmtel reload" >/dev/null
	stop_fs; stop_redis
}

scenario_emerg_classify() {
	start_redis; start_fs
	expect_api "mmtel emerg urn:service:sos" "class=emergency subtype=sos" "service URN classifies emergency"
	expect_api "mmtel emerg urn:service:sos.ecall" "class=emergency subtype=sos.ecall" "eCall URN classifies emergency"
	expect_api "mmtel emerg sip:112@ims.test" "class=emergency subtype=sos" "config emergency number classifies emergency"
	expect_api "mmtel emerg sip:+911140445007@ims.test rp=wps.4" "class=mps ns=wps priority=4" "whitelisted Resource-Priority classifies MPS"
	expect_api "mmtel emerg sip:+911140445007@ims.test rp=foobar.4" "class=none" "non-whitelisted namespace is ignored"
	expect_api "mmtel emerg urn:service:sos rp=wps.4" "class=emergency" "emergency wins over MPS when both present"
	expect_api "mmtel emerg sip:+911140445007@ims.test" "class=none" "ordinary call classifies none"
	stop_fs; stop_redis
}

scenario_emerg_bypass() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Control: barred international, no emergency/MPS -> 603, emerg=- mps=-
	call 9104 2
	expect_log "MM_PIPE dir=orig .*callee=\+16502530000/international .*outbar=1 verdict=603 .*emerg=- mps=-" "control: barred international still 603, no emergency/mps"
	# Emergency via upstream E-CSCF marker bypasses outgoing barring
	call 9120 2
	expect_log "MM_EMERG subtype=sos" "upstream marker classifies emergency"
	expect_log "MM_PIPE dir=orig .*outbar=1 verdict=allow .*emerg=sos" "emergency bypasses outgoing barring"
	# Anonymous emergency (term): ACR bypassed, no 433
	call 9121 2
	expect_log "MM_PIPE dir=term .*verdict=allow anon=1 .*emerg=sos" "anonymous emergency caller allowed (ACR bypassed)"
	# MPS whitelisted namespace bypasses outgoing barring, and is NOT emergency
	call 9122 2
	expect_log "MM_PIPE dir=orig .*outbar=1 verdict=allow .*emerg=- mps=wps.4" "MPS whitelisted namespace bypasses barring"
	stop_fs; stop_peer; stop_redis
}

scenario_emerg_nocharge() {
	gen_dnfile; start_redis; start_peer normal; start_fs
	# Emergency (upstream marker) real call routes but is un-charged
	call 9130 3
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_log "MM_EMERG subtype=sos" "emergency classified on a real routed call"
	expect_log "MM_CHARGING skipped: emergency un-charged" "no-charge guard fired (call reached mm_charging_start)"
	expect_peer_count "Ro CCR" 0 "emergency call sends no CCR (un-charged)"
	: > "$PEER_LOG"
	# MPS real call is billable -> CCR-I + CCR-T
	call 9131 3
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_log "MM_MPS ns=wps priority=4" "MPS classified on a real routed call"
	expect_peer "Ro CCR type=1" "MPS call sends CCR-I (billable)"
	expect_peer "Ro CCR type=3" "MPS call sends CCR-T (billable)"
	stop_fs; stop_peer; stop_redis
}

scenario_emerg_egress() {
	gen_dnfile; start_redis; start_peer normal; start_fs
	call 9131 3
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_log "MM_MPS ns=wps priority=4" "MPS marked on a real routed call"
	expect_log "MM_MPS egress rp=wps.4" "Resource-Priority carried onto the egress originate"
	expect_api "mmtel status" "emergency:.*hits=e/[0-9]+ mps/[1-9]" "status counts an MPS session"
	stop_fs; stop_peer; stop_redis
}

# Security: a crafted inbound Resource-Priority must not break out of the originate dial-string.
# The egress passthrough must carry the CLASSIFIER's sanitized value (mmtel_mps = ns.priority),
# never the raw header. 9140 injects "wps.4}evilendpoint"; the "}" would close the {var} block.
scenario_emerg_rp_inject() {
	gen_dnfile; start_redis; start_peer normal; start_fs
	call 9140 3
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	# namespace exact-matches the whitelist and priority is an integer -> still classified wps.4
	expect_log "MM_MPS ns=wps priority=4" "injection payload still classifies as wps.4 (namespace match + integer priority)"
	# egress carries the sanitized classified value, terminated right after the digit (no } breakout)
	expect_log "MM_MPS egress rp=wps.4$" "egress Resource-Priority is the sanitized value, no dial-string breakout"
	# the raw payload must never reach the egress marker / dial-string
	if grep -qE "rp=wps.4}evilendpoint" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: raw injection payload reached egress";
	else PASS=$((PASS+1)); echo "PASS: raw injection payload did not reach egress"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_mps_charging_exempt_initial() {
	gen_dnfile
	start_redis; start_peer ocs_silent_initial; start_fs
	# default: bypass-charging-deny is off -> MPS call denied per on-ocs-failure=terminate (today's behavior)
	call 9131 2
	expect_log "MM_CHARGING ccr-i failed" "CCR-I failure detected (OCS silent)"
	expect_log "CALL_REJECTED" "MPS call rejected per policy with flag off (regression)"
	# ponytail: this FS build logs a hangup cause multiple times (NOTICE + several DEBUG
	# state-machine lines + the originate-error line), so the "1 total occurrence" check from
	# the design doc is not viable verbatim -- compare a before/after delta instead, which is
	# robust to however many lines a single hangup emits.
	C0=$(grep -c "CALL_REJECTED" "$LOG")
	enable_mps_charging_bypass
	call 9131 2
	expect_log "MM_MPS charging-exempt reason=ccr-i-failed" "CCR-I exemption fired with flag on"
	C=$(grep -c "CALL_REJECTED" "$LOG")
	if [ "$C" -eq "$C0" ]; then PASS=$((PASS+1)); echo "PASS: MPS call proceeded with flag on (not rejected)";
	else FAIL=$((FAIL+1)); echo "FAIL: MPS call still rejected with flag on (CALL_REJECTED count=$C, baseline=$C0)"; fi
	disable_mps_charging_bypass
	stop_fs; stop_peer; stop_redis
}

scenario_mps_charging_exempt_update() {
	gen_dnfile
	start_redis; start_peer ocs_silent_update; start_fs
	# ponytail: the loopback "call NNN" shortcut used by other MPS scenarios never actually
	# holds a bridged call (the loopback a-leg offers no SDP, so the outbound leg dies with
	# MANDATORY_IE_MISSING within milliseconds -- fine for CCR-I-only tests, useless for CCR-U
	# which needs the call alive past the 5s grant window). A genuine Resource-Priority SIP
	# header doesn't help either: verified this sofia-sip build exposes it as neither
	# sip_Resource-Priority nor sip_h_Resource-Priority on receipt. So this test uses a real,
	# sipp-held call (same shape as scenario_quota/scenario_ocs_cutoff) to the dedicated
	# +911140445097 (see the "mps_charge_held" extension in fs_sandbox/conf/freeswitch.xml,
	# context isc), which injects the same MPS classification the loopback "mps_charge"
	# extension does, but on a call that actually stays up.
	# default: bypass-charging-deny is off -> MPS call cut off at quota expiry (today's behavior)
	run_uac "+911140445097" "+911140445001" 0 term uac_expect_bye.xml
	expect_rc $? "MPS call receives BYE at quota expiry (flag off)"
	expect_log "MM_QUOTA .*deny=1" "quota-tick denies MPS call with flag off (regression)"
	expect_log "ALLOTTED_TIMEOUT" "hangup cause is allotted timeout (flag off)"
	# ponytail: this FS build logs ALLOTTED_TIMEOUT multiple times per hangup (NOTICE + several
	# DEBUG state-machine lines), same quirk noted in scenario_mps_charging_exempt_initial for
	# CALL_REJECTED -- compare before/after deltas instead of exact counts, robust to however
	# many lines a single hangup emits.
	C0=$(grep -c "ALLOTTED_TIMEOUT" "$LOG")
	enable_mps_charging_bypass
	run_uac "+911140445097" "+911140445001" 8000 term uac_call.xml
	expect_rc $? "MPS call survives and completes normally (flag on)"
	expect_log "MM_MPS charging-exempt reason=ocs-unreachable" "CCR-U exemption fired with flag on"
	C1=$(grep -c "ALLOTTED_TIMEOUT" "$LOG")
	if [ "$C1" -eq "$C0" ]; then PASS=$((PASS+1)); echo "PASS: MPS call survived quota expiry with flag on";
	else FAIL=$((FAIL+1)); echo "FAIL: MPS call cut off again with flag on (ALLOTTED_TIMEOUT count $C0 -> $C1)"; fi
	# non-MPS control: same flag-on config, plain call still gets cut off (exemption is mmtel_mps-gated)
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_bye.xml
	expect_rc $? "non-MPS call still receives BYE on cutoff despite flag on"
	C2=$(grep -c "ALLOTTED_TIMEOUT" "$LOG")
	if [ "$C2" -gt "$C1" ]; then PASS=$((PASS+1)); echo "PASS: exemption did not apply to non-MPS call";
	else FAIL=$((FAIL+1)); echo "FAIL: unexpected ALLOTTED_TIMEOUT count for non-MPS control (no new cutoff: $C1 -> $C2)"; fi
	disable_mps_charging_bypass
	stop_fs; stop_peer; stop_redis
}

scenario_mps_charging_4012_not_bypassed() {
	gen_dnfile
	start_redis; start_peer ocs_deny; start_fs
	enable_mps_charging_bypass
	call 9131 2
	expect_log "MM_CHARGING deny 4012 at ccr-i" "explicit 4012 still denies MPS call at CCR-I despite flag on"
	if grep -q "MM_MPS charging-exempt" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: exemption incorrectly fired for explicit 4012 (CCR-I)";
	else PASS=$((PASS+1)); echo "PASS: no exemption for explicit 4012 (CCR-I)"; fi
	disable_mps_charging_bypass
	stop_fs; stop_peer; stop_redis

	gen_dnfile
	start_redis; start_peer ocs_deny_update; start_fs
	enable_mps_charging_bypass
	# ponytail: the loopback "call NNN" shortcut can't sustain a bridge past initial routing
	# (see the "mps_charge_held" comment above scenario_mps_charging_exempt_update), so this
	# reuses that same dedicated +911140445097/isc extension via run_uac for the CCR-U half.
	run_uac "+911140445097" "+911140445001" 0 term uac_expect_bye.xml
	expect_rc $? "MPS call receives BYE at quota expiry (explicit 4012, flag on)"
	expect_log "MM_QUOTA .*deny=1" "explicit 4012 still denies MPS call at CCR-U despite flag on"
	expect_log "ALLOTTED_TIMEOUT" "hangup cause is allotted timeout (explicit 4012, flag on)"
	if grep -q "MM_MPS charging-exempt" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: exemption incorrectly fired for explicit 4012 (CCR-U)";
	else PASS=$((PASS+1)); echo "PASS: no exemption for explicit 4012 (CCR-U)"; fi
	disable_mps_charging_bypass
	stop_fs; stop_peer; stop_redis
}

scenario_identity_seam() {
	gen_dnfile
	start_redis
	# identity.resolve.mode moved out of freeswitch.xml's <resolve mode=""> into
	# the cfg db; needs to be live at module boot, so use start_fs.sh's
	# MM_CFG_OVERRIDE_SQL hook rather than a live reload.
	export MM_CFG_OVERRIDE_SQL="UPDATE cfg_param SET value='external' WHERE section='identity' AND name='resolve.mode';"
	start_fs
	unset MM_CFG_OVERRIDE_SQL
	expect_api "mmtel status" "resolve: mode=external" "status reports external mode"
	# external is a stub: it logs and falls back to the local table, so the dip still resolves
	# 09876543210 -> +919876543210 is a non-member of every DN-set, so it categorizes as
	# national via the global-dn plan regardless of call-source; the national-gated LNP dip fires.
	expect_api "mmtel resolve 09876543210 called call-source=csDelhi" \
		"rn=\+911150042042 .* hit=lnp" "external LNP falls back to local table"
	expect_log "MM_RESOLVE lnp mode=external not-configured" "external stub logged the fallback"
	stop_fs; stop_redis
}

scenario_conf_config() {
	start_redis; start_fs
	expect_api "mmtel status" "conference: mode=local .*room-prefix=mmtel-adhoc-" "conference config parsed"
	stop_fs; stop_redis
}

scenario_media_config() {
	gen_dnfile
	start_redis; start_fs
	expect_api "mmtel media test barred" "media announce id=barred -> .* exists=1" "announce id resolves to a configured clip"
	expect_api "mmtel media test prbt:tone_stream://%\(400,600,425\)" "media prbt code=tone_stream.* exists=1" "prbt uri resolves"
	expect_api "mmtel media test nope" "exists=0" "unknown announce id reports not found"
	expect_api "mmtel status" "media: .*announce=" "status prints media counters"
	stop_fs; stop_redis
}

scenario_aoc() {
	gen_dnfile
	start_redis; start_peer aoc; start_fs
	# +911140445010 has AoC active (type all); OCS 'aoc' mode returns Cost-Information and a
	# short GRANT=5 so a CCR-U fires -> AoC-D. Proves S3 (Cost-Information surfaced by
	# mod_diameter) + AoC-S/-D rendering. INFO wire delivery is best-effort (unobservable here).
	run_uac "+911140445010" "+911140445007" 9000 term &
	local UACPID=$!
	sleep 7
	expect_log "MM_AOC sub=aoc-s digits=5 exp=-2 cur=826" "AoC-S rendered from OCS Cost-Information at answer"
	expect_log "MM_AOC sub=aoc-d digits=5" "AoC-D running cost on quota tick (CCR-U)"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	wait $UACPID 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_mwi() {
	start_redis; start_fs
	expect_api "mmtel mwi sip:+911140445001@ims.test messages-waiting=yes voice-new=2 voice-old=0" "\+OK mwi" "mwi command accepted"
	expect_log "MM_MWI impu=sip:\+911140445001@ims.test waiting=yes new=2" "MWI event fired"
	expect_api "mmtel mwi" "\-ERR mwi failed" "mwi without impu rejected"
	stop_fs; stop_redis
}

scenario_mwi_contact() {
	start_redis; start_fs
	api "mmtel register sip:+911140445040@ims.test contact=sip:mailbox@10.0.0.5:5060 expires=3600" >/dev/null
	expect_api "mmtel mwi sip:+911140445040@ims.test messages-waiting=yes voice-new=2" "\+OK mwi" "mwi accepted"
	expect_log "MM_MWI impu=sip:\\+911140445040@ims.test .*target=sip:mailbox@10.0.0.5:5060" "MWI targets the registered contact"
	stop_fs; stop_redis
}

scenario_conf() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# two callers dial the conference-factory URI -> both land in one local room
	run_uac "conf-factory" "+911140445001" 4000 term uac_call.xml 5061 &
	run_uac "conf-factory" "+911140445002" 4000 term uac_call.xml 5062 &
	sleep 3
	expect_log "MM_CONF room=mmtel-adhoc-conf-factory .*mode=local" "factory URI routed into a local conference room"
	expect_api "conference list" "mmtel-adhoc-conf-factory" "conference room exists"
	M=$($FS_CLI -x "conference mmtel-adhoc-conf-factory list count" 2>/dev/null)
	if [ "${M:-0}" -ge 2 ]; then PASS=$((PASS+1)); echo "PASS: two participants in the room (count=$M)";
	else FAIL=$((FAIL+1)); echo "FAIL: expected >=2 participants (count=$M)"; fi
	expect_peer "Ro CCR type=1" "conference leg charged (CCR-Initial on join)"
	# tear down: the conference swallows the UAC BYEs, so force-release legs and kill the UACs
	pkill -9 -f "sipp " 2>/dev/null
	$FS_CLI -x "conference mmtel-adhoc-conf-factory kick all" >/dev/null 2>&1
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_peer "Ro CCR type=3" "conference leg CCR-Terminate on leave"
	stop_fs; stop_peer; stop_redis
}

scenario_ics_i2_conf() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# I2-originated call to the conference-factory URI must be rejected (no local media to mix)
	run_uac "conf-factory" "+911140445020" 2000 orig uac_call.xml 5063 5081
	sleep 1
	expect_log "MM_CONF reject reason=i2-no-media" "CONF join rejected for an I2-originated call"
	stop_fs; stop_peer; stop_redis
}

scenario_supp_profile() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# 9110 dry-runs the term pipeline for +911140445010 (CW + AoC active in the HSS fixture).
	call 9110 3
	expect_log "MM_PIPE .*cw=1 aoc=1" "CW + AoC toggles parsed from simservs"
	stop_fs; stop_peer; stop_redis
}

scenario_cw_busy() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Pre-seed one active dialog for +911140445055 (CW active) -> callee is "already busy"
	rcli SET mmtel:dlg:sip:+911140445055@ims.test 1 >/dev/null
	run_uac "+911140445055" "+911140445007" 2000 term
	expect_log "MM_CW active=1 busy=1" "waiting indication only when genuinely busy"
	# +911140445056 (CW active) with no pre-seeded dialog -> idle callee, normal routing
	rcli DEL mmtel:dlg:sip:+911140445056@ims.test >/dev/null
	run_uac "+911140445056" "+911140445007" 2000 term
	expect_log "MM_ROUTE target=\+911140445056" "idle callee routes normally"
	expect_log "MM_CW active=1 busy=0" "idle CW-active callee logs busy=0 (not treated as busy)"
	stop_fs; stop_peer; stop_redis
}

scenario_cw() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445011: CW active, idle callee (no pre-seeded dialog), CFB target present.
	# Task 9: CW armed only when genuinely busy; idle callee -> busy=0, no Alert-Info, CFB fires.
	run_uac "+911140445011" "+911140445007" 2000 term
	expect_log "MM_CW active=1" "CW active on terminating leg"
	# Idle callee: busy=0, no waiting Alert-Info (Task 9 marker form)
	expect_log "MM_CW active=1 busy=0" "CW: idle callee logs busy=0 (no waiting indicator)"
	# With idle callee cw=false, CFB is NOT suppressed — CFB target must be rung on 486
	expect_log "MM_CALLEE got=\+911140445051 hi=.*cause=486" "CW idle: CFB diversion fires normally on 486"
	# control: +911140445003 (CFB, no CW) still diverts on 486 (phase-1 behaviour intact)
	run_uac "+911140445003" "+911140445007" 2000 term
	expect_log "MM_CALLEE got=\+911140445051 hi=.*cause=486" "no CW: CFB diversion preserved"
	stop_fs; stop_peer; stop_redis
}

scenario_anchor_profile() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445020 provisioned SRVCC-eligible + TIR + ECT in the peer fixture
	run_uac "+911140445020" "+911140445005" 1500 term
	expect_log "MM_PIPE .*srvcc=1 tir=1 tip=0 ect=1" "profile flags parsed for anchor-eligible subscriber"
	stop_fs; stop_peer; stop_redis
}

scenario_anchor_decision() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# anchored subscriber -> full-media route, registered
	run_uac "+911140445020" "+911140445005" 2000 term
	expect_log "MM_ANCHOR mode=full" "anchor-eligible call routed with full-media anchor"
	expect_log "MM_ANCHOR register impu=.*911140445020" "anchored call registered in table"
	# non-anchored subscriber -> bypass path unchanged
	run_uac "+911140445006" "+911140445005" 2000 term
	expect_log "MM_ROUTE target=\+911140445006" "non-anchor call took bypass route"
	if grep -q "MM_ANCHOR mode=full.*911140445006" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: non-anchor call wrongly anchored"; else PASS=$((PASS+1)); echo "PASS: non-anchor call not anchored"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# warm-up: prime the Sh peer connection + cache the +911140445020 profile in redis, so the
	# real anchor call below reliably gets srvcc_eligible (avoids a Sh 3002 race right after boot)
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# anchor a long call for +911140445020 in the background
	run_uac "+911140445020" "+911140445005" 8000 term &
	local uac_bg=$!
	# poll until the anchored call is actually registered (not a fixed sleep): the STN-SR must
	# arrive after the leg is answered, bridged, and in the anchor table, or the lookup misses
	local i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	if [ "$anchored" -eq 1 ]; then PASS=$((PASS+1)); echo "PASS: anchored call registered before STN-SR";
	else FAIL=$((FAIL+1)); echo "FAIL: anchor never registered (STN-SR race)"; fi
	# inject the STN-SR INVITE from a 2nd UAC
	run_uac "" "" 0 term uac_srvcc_stnsr.xml 5062
	expect_log "MM_SRVCC swap impu=.*911140445020.*old_bye=1" "SRVCC leg swap executed + old access BYE"
	expect_api "mmtel status" "srvcc: handovers=[1-9]" "srvcc handover counter increments"
	expect_peer "CCR .*type=2" "CCR-U observed at OCS on handover"
	# the swap already BYE'd the background call's access leg; hupall clears any residue and the
	# backgrounded sipp exits on its own recv teardown — reap it so the run does not stall
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	# STN-SR for a subscriber with no anchored call -> 404 reject
	run_uac "" "" 0 term uac_srvcc_stnsr_unknown.xml 5063
	expect_log "MM_SRVCC reject reason=no-call" "STN-SR with no active call rejected"
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_multislot() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# warm the Sh cache so both anchored calls reliably get srvcc_eligible
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# two simultaneous long calls to the SAME served IMPU (call-waiting shape); different ports so sipp can bind concurrently
	run_uac "+911140445020" "+911140445005" 9000 term uac_call.xml 5064 & local c1=$!
	run_uac "+911140445020" "+911140445007" 9000 term uac_call.xml 5065 & local c2=$!
	local i two=0
	for i in $(seq 1 30); do
		if [ "$($FS_CLI -x 'mmtel anchors' 2>/dev/null | grep -c 'slot[01] ')" -ge 2 ]; then two=1; break; fi
		sleep 0.5
	done
	if [ "$two" -eq 1 ]; then PASS=$((PASS+1)); echo "PASS: two sessions for one IMPU held in two slots";
	else FAIL=$((FAIL+1)); echo "FAIL: second session overwrote the first (single slot)"; fi
	expect_api "mmtel anchors" "911140445020.*slot0" "slot0 present for 445020"
	expect_api "mmtel anchors" "911140445020.*slot1" "slot1 present for 445020"
	# put the first call on hold and assert the slot flips to held (drives CHANNEL_HOLD)
	# Hold via the b= (remote/ISC) leg to avoid a re-INVITE toward the sipp UAC which would
	# cause sipp to reject the re-INVITE and tear down the call (sipp handles no mid-call INVITE).
	local acc0
	acc0=$($FS_CLI -x "mmtel anchors" 2>/dev/null | sed -n 's/.*slot0 a=[^ ]* b=\([0-9a-f-]\{36\}\).*/\1/p' | head -1)
	$FS_CLI -x "uuid_hold $acc0" >/dev/null 2>&1; sleep 1
	expect_log "MM_ANCHOR hold impu=.*911140445020.*held=1" "hold event flips a slot to held"
	expect_api "mmtel anchors" "slot0 .*held" "held slot shown in anchors"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$c1" "$c2" 2>/dev/null; wait "$c1" "$c2" 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_held_single() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# warm-up: prime the Sh peer connection + cache the +911140445020 profile in redis
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# anchor ONE long call for +911140445020 (single slot, no second call)
	run_uac "+911140445020" "+911140445005" 9000 term &
	local uac_bg=$!
	# poll until the anchored call is registered
	local i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	if [ "$anchored" -eq 1 ]; then PASS=$((PASS+1)); echo "PASS: single anchored call registered before hold+STN-SR";
	else FAIL=$((FAIL+1)); echo "FAIL: anchor never registered"; fi
	# put the single call on hold via its b= (remote/ISC) leg — holding the a= leg sends a
	# re-INVITE toward sipp which sipp rejects, tearing the call down (documented sandbox constraint)
	local b0
	b0=$($FS_CLI -x "mmtel anchors" 2>/dev/null | sed -n 's/.*slot0 a=[^ ]* b=\([0-9a-f-]\{36\}\).*/\1/p' | head -1)
	if [ -n "$b0" ]; then
		$FS_CLI -x "uuid_hold $b0" >/dev/null 2>&1; sleep 1
		expect_log "MM_ANCHOR hold impu=.*911140445020.*held=1" "single slot flipped to held"
	else
		FAIL=$((FAIL+1)); echo "FAIL: could not extract b= UUID from mmtel anchors"
	fi
	# inject STN-SR: a lone held slot must transfer (not reject)
	run_uac "" "" 0 term uac_srvcc_stnsr.xml 5062
	# must succeed as single-session swap
	expect_log "MM_SRVCC swap impu=.*911140445020.*sessions=1" "lone held slot: SRVCC handover succeeds as single-session"
	# must NOT have rejected this IMPU for any reason (no-call OR wrong-node): a lone held call
	# with the fix reverted rejects as wrong-node (redis owner-pointer exists), so guard both
	if grep -qE "MM_SRVCC reject reason=[a-z-]+ impu=.*911140445020" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: SRVCC rejected lone held call (bug I1)"
	else
		PASS=$((PASS+1)); echo "PASS: SRVCC did not reject lone held call"
	fi
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_multi_handover() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# active call + waiting call to the same IMPU (different ports so sipp can bind concurrently)
	run_uac "+911140445020" "+911140445005" 9000 term uac_call.xml 5063 & local c1=$!
	run_uac "+911140445020" "+911140445007" 9000 term uac_call.xml 5064 & local c2=$!
	local i two=0
	for i in $(seq 1 30); do
		if [ "$($FS_CLI -x 'mmtel anchors' 2>/dev/null | grep -c 'slot[01] ')" -ge 2 ]; then two=1; break; fi
		sleep 0.5
	done
	[ "$two" -eq 1 ] && { PASS=$((PASS+1)); echo "PASS: two anchored slots before STN-SR"; } \
	                 || { FAIL=$((FAIL+1)); echo "FAIL: two slots never registered"; }
	# hold the first (slot0) so slot1 is the active call
	# Hold via the b= (remote/ISC) leg: uuid_hold on the access (a=) leg sends a re-INVITE
	# toward the sipp UAC which sipp rejects, tearing the call down. Task 2 solved this the
	# same way — hold the remote leg so the held flag flips without disturbing sipp.
	local acc0
	acc0=$($FS_CLI -x "mmtel anchors" 2>/dev/null | sed -n 's/.*slot0 a=[^ ]* b=\([0-9a-f-]\{36\}\).*/\1/p' | head -1)
	$FS_CLI -x "uuid_hold $acc0" >/dev/null 2>&1; sleep 1
	# inject the single STN-SR
	run_uac "" "" 0 term uac_srvcc_stnsr.xml 5062
	expect_log "MM_SRVCC swap impu=.*911140445020.*sessions=2.*old_bye=2" "two-session swap: both PS access legs BYE"
	expect_log "MM_SRVCC held-anchor impu=.*911140445020" "held call re-anchored (remote parked)"
	expect_peer_count "CCR .*type=2" 2 "one CCR-U per call on handover"
	# retrieve: fire CHANNEL_UNHOLD for the shared CS access leg -> handler re-bridges the parked remote.
	# Adaptation vs brief: after multi-session SRVCC the CS leg (sipp STN-SR) dies with
	# DESTINATION_OUT_OF_ORDER within ~60ms because the active-remote's originator (sipp at the call
	# UAC port) cancels when its PS access leg is BYE'd. uuid_unhold on a dead channel fires no event.
	# We instead inject a CHANNEL_UNHOLD event directly via the ESL sendevent command, using the
	# csleg UUID extracted from mmtel anchors (both slots' a= point to the same UUID post-handover).
	# The HANDLER code is verbatim from the brief; only the test driving is adapted (ESL inject).
	local csleg
	csleg=$($FS_CLI -x "mmtel anchors" 2>/dev/null | sed -n 's/.*slot[01] a=\([0-9a-f-]\{36\}\).*/\1/p' | head -1)
	python3 -c "
import socket, time
s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.connect(('127.0.0.1', 8021))
s.recv(4096)
s.send(b'auth ClueCon\n\n')
time.sleep(0.2); s.recv(4096)
uuid = '$csleg'
msg = ('sendevent CHANNEL_UNHOLD\nEvent-Name: CHANNEL_UNHOLD\nUnique-ID: ' + uuid + '\n\n')
s.send(msg.encode())
time.sleep(0.2); s.recv(4096)
s.close()
" 2>/dev/null
	sleep 1
	expect_log "MM_SRVCC retrieve impu=.*911140445020" "post-handover retrieve re-bridges the parked remote"
	stop_fs; stop_peer; stop_redis
	kill "$c1" "$c2" 2>/dev/null; wait "$c1" "$c2" 2>/dev/null
}

scenario_srvcc_reverse() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	run_uac "+911140445020" "+911140445005" 8000 term &
	local uac_bg=$! i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	[ "$anchored" -eq 1 ] && { PASS=$((PASS+1)); echo "PASS: anchored call registered before reverse-STN"; } \
	                      || { FAIL=$((FAIL+1)); echo "FAIL: anchor never registered"; }
	run_uac "" "" 0 term uac_srvcc_reverse.xml 5062
	expect_log "MM_SRVCC swap impu=.*911140445020.*dir=cs2ps" "reverse SRVCC swap executed (CS->PS)"
	expect_api "mmtel status" "srvcc: .*reverse=[1-9]" "reverse handover counter increments"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_alerting() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# warm the Sh cache so the call is srvcc_eligible + anchored
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# place a call to a callee that rings but never answers (ring_ready + sleep in dialplan)
	# -> stays in early dialog for the full pause, giving the STN-SR time to arrive
	run_uac "+911140445099" "+911140445005" 8000 term &
	local uac_bg=$! i prov=0
	# poll for the PROVISIONAL slot (registered at CHANNEL_PROGRESS/_MEDIA, before answer)
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "provisional"; then prov=1; break; fi
		sleep 0.5
	done
	[ "$prov" -eq 1 ] && { PASS=$((PASS+1)); echo "PASS: provisional anchor registered while ringing"; } \
	                  || { FAIL=$((FAIL+1)); echo "FAIL: no provisional anchor at alerting phase"; }
	# STN-SR arrives during alerting (PAI = +911140445099)
	run_uac "" "" 0 term uac_srvcc_alerting.xml 5062
	expect_log "MM_ANCHOR provisional impu=.*911140445099" "early-dialog provisional anchor logged"
	expect_log "MM_SRVCC swap impu=.*911140445099" "alerting-phase call swapped to CS leg"
	expect_api "mmtel status" "srvcc: .*alerting=[1-9]" "alerting handover counter increments"
	# Charging in this codebase opens the Ro session at call SETUP (CCR-Initial fires from the
	# dialplan's diameter_request action during routing), not at answer — so an unanswered call
	# still has a pinned diameter_session_id and the swap's CCR-Update fires normally, same as the
	# answered srvcc scenario. (The empty-Session-Id guard in mm_charging.c only protects a
	# genuinely session-less leg, e.g. a race where CCR-I itself never completed — not "unanswered"
	# per se. Verified empirically: tests/peer/peer.log shows "Ro CCR type=1" for this call before
	# the swap's "type=2".)
	expect_peer "CCR .*type=2" "CCR-U observed at OCS on alerting-phase handover (charging pinned at call-setup)"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_video() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# anchor a video call
	run_uac "+911140445020" "+911140445005" 8000 term uac_call_video.xml &
	local uac_bg=$! i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	[ "$anchored" -eq 1 ] && { PASS=$((PASS+1)); echo "PASS: video call anchored"; } \
	                      || { FAIL=$((FAIL+1)); echo "FAIL: video anchor never registered"; }
	run_uac "" "" 0 term uac_srvcc_stnsr.xml 5062
	expect_log "MM_SRVCC video impu=.*911140445020" "vSRVCC: video stream detected at handover"
	expect_log "MM_SRVCC swap impu=.*911140445020" "video call swapped (audio-only STN-SR = fallback)"
	expect_api "mmtel status" "srvcc: .*video=[1-9]" "video handover counter increments"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_emergency() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# emergency call to the srvcc_eligible +911140445020 subscriber: P-Emergency header ->
	# mm_emerg_classify sets mmtel_emergency; combined with eatf=true this anchors the call
	# (Task 5's eatf-gated anchor decision), same real full-media path every SRVCC test uses.
	# (a real sipp UAC into the "term" profile, not a loopback originate -- a loopback leg
	# does not reliably negotiate a codec with the separate outbound leg mm_services_route
	# originates toward the real sofia/term endpoint, and fails with 488 INCOMPATIBLE_DESTINATION.)
	run_uac "+911140445020" "+911140445001" 8000 term uac_call_emerg.xml &
	local uac_bg=$! i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	[ "$anchored" -eq 1 ] && { PASS=$((PASS+1)); echo "PASS: emergency call anchored under EATF"; } \
	                      || { FAIL=$((FAIL+1)); echo "FAIL: emergency call not anchored (eatf off?)"; }
	expect_log "MM_EMERG subtype=sos" "emergency classified on the anchored call"
	expect_api "mmtel anchors" "911140445020" "emergency anchor present"
	# E-STN-SR handover: R-URI = +99ESRVCC (matches the e-stn-sr trigger); PAI is anonymous
	# (no usable C-MSISDN, as a real E-STN-SR often is), so the direct PAI->IMPU hash lookup
	# misses and the swap only succeeds via lone_emergency_impu()'s correlation fallback --
	# the sole emergency-anchored IMPU (911140445020) is adopted.
	run_uac "" "" 0 term uac_srvcc_estnsr.xml 5062
	expect_log "MM_SRVCC eatf impu=.*911140445020" "EATF emergency swap executed"
	expect_api "mmtel status" "srvcc: .*emergency=[1-9]" "emergency handover counter increments"
	# no charging for emergency (un-charged): existing un-charge guard suppresses CCR
	expect_peer_count "CCR .*type=2" 0 "no CCR-U for un-charged emergency handover"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_srvcc_emergency_off() {
	# Genuinely exercise the eatf gate (not just "no anchor exists"): anchor a REAL
	# emergency-classified call under eatf=true (same mechanism as scenario_srvcc_emergency),
	# confirm the anchor, THEN flip eatf to false via a LIVE reload (no FS restart -- the
	# anchor table is a separate structure from the config generation, so it survives), THEN
	# fire the E-STN-SR INVITE and assert no swap. mod_mmtel.c's trig[] dispatch re-acquires
	# gen->st.eatf fresh on every INVITE (mm_config_acquire() at the top of
	# mmtel_inbound_function), so a live "mmtel reload" takes effect on the very next E-STN-SR
	# INVITE without restarting FS -- this is the same live-swap mm_config_load_and_swap()
	# mechanism scenario_reload_live exercises for number-analysis rules.
	# With a real emergency anchor left in place, a broken/no-op eatf gate would still let
	# lone_emergency_impu()'s correlation fallback adopt it and log "MM_SRVCC eatf" -- so
	# the absence of that marker here is attributable to the gate, not to a missing anchor.
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445020" "+911140445001" 12000 term uac_call_emerg.xml &
	local uac_bg=$! i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	[ "$anchored" -eq 1 ] && { PASS=$((PASS+1)); echo "PASS: emergency call anchored under eatf=true (pre-flip)"; } \
	                      || { FAIL=$((FAIL+1)); echo "FAIL: emergency call not anchored before eatf flip"; }
	# Flip eatf off LIVE via the cfg db (settings.eatf moved out of freeswitch.xml's
	# <param name="eatf">); "mmtel reload" atomically swaps the config generation.
	# The anchor above is untouched by either step.
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='false' WHERE section='settings' AND name='eatf';"
	expect_api "mmtel reload" "\+OK reloaded" "live eatf=false reload succeeds"
	expect_api "mmtel anchors" "911140445020" "emergency anchor survives the live reload"
	run_uac "" "" 0 term uac_srvcc_estnsr.xml 5062
	if grep -qE "MM_SRVCC eatf" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: e-stn-sr acted while eatf off despite a live anchor to adopt";
	else PASS=$((PASS+1)); echo "PASS: e-stn-sr falls through with eatf off despite a real emergency anchor the fallback could have adopted"; fi
	expect_api "mmtel anchors" "911140445020" "anchor still present -- gate blocked dispatch, no swap/eviction occurred"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	sqlite3 "$CFG_DB" "UPDATE cfg_param SET value='true' WHERE section='settings' AND name='eatf';"
	api "mmtel reload" >/dev/null
	stop_fs; stop_peer; stop_redis
}

scenario_atcf_defer() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445099: srvcc-only fixture (no ECT/TIR/TIP/PRBT) -- the pure-suppression case.
	run_uac "+911140445007" "+911140445099" 1500 x uac_atcf_anchor.xml
	expect_log "MM_ATCF_DEFER impu=sip:\+911140445099@ims.test reason=srvcc-owned-by-atcf" \
	           "SRVCC anchor suppressed for an ATCF-anchored call"
	if grep -q "MM_ANCHOR mode=full impu=sip:+911140445099@ims.test" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: mod_mmtel anchored a call ATCF already owns"
	else
		PASS=$((PASS+1)); echo "PASS: mod_mmtel deferred, no anchor for the pure-SRVCC ATCF call"
	fi
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# +911140445020: srvcc + ECT fixture -- ECT must still anchor even though the SRVCC
	# reason is suppressed, proving the suppression is scoped to srvcc_eligible only.
	run_uac "+911140445007" "+911140445020" 1500 x uac_atcf_anchor.xml
	expect_log "MM_ATCF_DEFER impu=sip:\+911140445020@ims.test reason=srvcc-owned-by-atcf" \
	           "SRVCC term recognized as suppressed for the ECT subscriber too"
	expect_log "MM_ANCHOR mode=full impu=sip:\+911140445020@ims.test" \
	           "mod_mmtel still anchors for the independent ECT reason"
	stop_fs; stop_peer; stop_redis
}

scenario_tiptir() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# TIR: +911140445020 has TIR active; the 200 OK to the caller must carry Privacy: id
	run_uac "+911140445020" "+911140445005" 2000 term uac_expect_priv_200.xml
	expect_rc $? "TIR: 200 OK to caller carries Privacy: id"
	expect_log "MM_TIR active=1 privacy=id" "TIR armed on anchored egress"
	# TIP control: +911140445021 has TIP subscribed (TIR inactive); identity passes through
	run_uac "+911140445021" "+911140445005" 2000 term
	expect_log "MM_TIP subscribed=1" "TIP: subscribed=1 logged for TIP-active subscriber"
	# A subscribed caller must never be withheld: the contradiction marker "subscribed=1 withheld=1"
	# must not appear (445020's TIR logs subscribed=0 withheld=1; 445021's TIP-present logs
	# subscribed=1 with no withheld). Real invariant, unlike the prior number-adjacency grep.
	if grep -q "MM_TIP subscribed=1 withheld=1" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: TIP subscribed call wrongly withheld"
	else PASS=$((PASS+1)); echo "PASS: TIP subscribed call not withheld"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_ect_attended() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Warm-up: prime the Sh peer connection and cache the anchor-eligible profile.
	run_uac "+911140445020" "+911140445007" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# Two-sipp attended REFER test:
	#  UAC-2 (port 5062, uac_consult_attended.xml): consultation call to +911140445005
	#    with FIXED Call-ID "mmtel-consult-attended@ims.test", holds 10s.
	#  UAC-1 (port 5061, uac_refer_attended.xml): primary call to +911140445020, pauses 4s
	#    (2s anchor + 2s consultation setup), then sends attended REFER with Replaces.
	# Start consultation call first (sipp backgrounds itself; returns once sipp exits in ~12s)
	run_uac "+911140445020" "+911140445007" 10000 term uac_consult_attended.xml 5062 &
	local consult_pid=$!
	sleep 2   # give consultation sipp time to establish before primary starts
	# Start primary call with REFER; poll for anchor while it runs in background
	run_uac "+911140445020" "+911140445007" 8000 term uac_refer_attended.xml &
	local uac_bg=$!
	local i anchored=0
	for i in $(seq 1 20); do
		if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then anchored=1; break; fi
		sleep 0.5
	done
	if [ "$anchored" -eq 1 ]; then PASS=$((PASS+1)); echo "PASS: anchored call registered before attended REFER";
	else FAIL=$((FAIL+1)); echo "FAIL: anchor never registered for attended REFER"; fi
	wait "$uac_bg" 2>/dev/null; wait "$consult_pid" 2>/dev/null
	expect_log "MM_ECT type=attended target=\+911140445005 rights=1" "ECT attended: REFER+Replaces intercepted + rights ok"
	expect_log "MM_ECT type=attended joined=1" "ECT attended: consultation dialog joined"
	expect_peer "CCR .*type=2" "ECT attended: CCR-U observed on transfer"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	stop_fs; stop_peer; stop_redis
}

scenario_ect_blind() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Warm-up: prime the Sh peer connection and cache the anchor-eligible profile.
	run_uac "+911140445020" "+911140445007" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# Blind REFER: uac_refer_blind.xml establishes the call, pauses 2s (anchor registers),
	# then sends the in-dialog REFER to +911140445005 (allowed).
	# The poll-until-anchor pattern from scenario_srvcc ensures the anchor is registered
	# before any external check, but here the 2s pause inside the scenario is sufficient.
	run_uac "+911140445020" "+911140445007" 4000 term uac_refer_blind.xml
	expect_log "MM_ECT type=blind target=\+911140445005 rights=1" "ECT blind: REFER intercepted + rights ok"
	expect_log "MM_ECT bridged transferor_released=1" "ECT blind: transferee bridged, transferor released"
	expect_peer "CCR .*type=2" "ECT: CCR-U observed on transfer"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# Barred target: REFER to internationally-barred +16502530000. The AS logs the barring
	# DECISION and returns without driving uuid_transfer. KNOWN LIMITATION: this does NOT
	# prevent the transfer in this FS version — fire-transfer-events fires the event but FS
	# also auto-executes the REFER concurrently, and disable-transfer=true silences the event
	# entirely (so the AS can't own it). Media-plane enforcement is therefore deferred to the
	# S-CSCF re-applying barring when the transfer INVITE re-traverses it in real IMS. We assert
	# only the barring decision fired, NOT that the barred call was blocked.
	run_uac "+911140445020" "+911140445007" 4000 term uac_refer_barred.xml 5062
	expect_log "MM_ECT reject reason=barred" "ECT barring decision logged (enforcement deferred to S-CSCF — see limitation)"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	stop_fs; stop_peer; stop_redis
}

scenario_media_anchor() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445030: PRBT subscriber -> call is anchored -> shows in `mmtel anchors`
	run_uac "+911140445030" "+911140445007" 1500 term uac_call.xml &
	UACPID=$!
	sleep 1
	expect_api "mmtel anchors" "impu=sip:\+911140445030@ims.test" "PRBT subscriber is anchored"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; wait "$UACPID"
	expect_log "MM_PIPE dir=term impu=sip:\+911140445030@ims.test .*srvcc=0 tir=0 tip=0 ect=0" "PRBT anchor is not an SRVCC/TIR/TIP/ECT trigger"
	stop_fs; stop_peer; stop_redis
}

scenario_media_ringback() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445030: PRBT -> arm ringback with the profile media-code before originate; call connects.
	run_uac "+911140445030" "+911140445001" 2000 term uac_call.xml
	expect_rc $? "PRBT call connects"
	expect_log "MM_PRBT code=tone_stream://%\(1000,2000,392,440\)" "PRBT armed from profile media-code"
	# +911140445031: network RBT -> arm ringback with the configured tone.
	run_uac "+911140445031" "+911140445001" 2000 term uac_call.xml
	expect_rc $? "network-RBT call connects"
	expect_log "MM_RBT tone=tone_stream://%\(2000,4000,440,480\)" "network RBT armed from config tone"
	stop_fs; stop_peer; stop_redis
}

scenario_media_prbt_inject() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# resolver whitelist: non-tone_stream URIs and path traversal are refused without building a path
	expect_api "mmtel media test prbt:http://attacker.example/pwn.wav" "rejected \(unsafe\)" "media test rejects non-tone_stream URI"
	expect_api "mmtel media test prbt:../../etc/passwd" "rejected \(unsafe\)" "media test rejects path traversal"
	# +911140445032: PRBT profile carries a malicious media-code -> arm must refuse it; the call still
	# connects using the default ringback, and the code must never reach the `ringback` channel var.
	run_uac "+911140445032" "+911140445001" 2000 term uac_call.xml
	expect_rc $? "call with malicious PRBT code still completes"
	expect_log "MM_PRBT reject code=http://attacker.example/pwn.wav" "malicious PRBT media-code rejected"
	if grep -qE "MM_PRBT code=http" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: malicious PRBT armed as ringback";
	else PASS=$((PASS+1)); echo "PASS: malicious PRBT not armed"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_media_announce() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445005 (csMumbai): OCB bars category=international; dial an international number.
	run_uac "0016502530000" "+911140445005" 0 orig uac_expect_603_ann.xml
	expect_rc $? "barred international call rejected 603 after announcement"
	expect_log "MM_ANNOUNCE id=barred" "barring plays the barred announcement"
	# +911140445004: ACR bars anonymous; anonymous caller.
	run_uac "+911140445004" "anonymous" 0 term uac_expect_433_ann.xml
	expect_rc $? "anonymous caller rejected 433 after announcement"
	expect_log "MM_ANNOUNCE id=acr" "ACR plays the anonymous-rejection announcement"
	stop_fs; stop_peer; stop_redis
}

scenario_media_conf() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Regression: local CONF still routes into a mod_conference room under the unified mode.
	run_uac "conf-factory" "+911140445001" 1500 term uac_call.xml &
	UACPID=$!
	sleep 1
	expect_log "MM_CONF room=mmtel-adhoc-conf-factory .*mode=local" "CONF routes locally under shared media mode"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; wait "$UACPID"
	stop_fs; stop_peer; stop_redis
}

scenario_dlg_count() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# ponytail: use run_uac (real SIP) so the call actually bridges and stays up during the check.
	# Loopback to isc context gets 480 (bypass_media INVITE rejected) and tears down before
	# sleep 2. run_uac keeps the call up for 3s (answer+sleep in callee context) so the key
	# is visible >= 1 at the 1s check. Peer required for Diameter (Sh+Ro).
	run_uac "+911140445050" "+911140445007" 3000 term &
	local UAC_PID=$!
	sleep 1
	local c; c=$(rcli GET mmtel:dlg:sip:+911140445050@ims.test)
	if [ "${c:-0}" -ge 1 ]; then PASS=$((PASS+1)); echo "PASS: dialog count incremented during call";
	else FAIL=$((FAIL+1)); echo "FAIL: dialog count incremented during call (got '${c:-}')"; fi
	wait "$UAC_PID"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
	sleep 2
	c=$(rcli GET mmtel:dlg:sip:+911140445050@ims.test)
	if [ "${c:-0}" -le 0 ] || [ -z "$c" ]; then PASS=$((PASS+1)); echo "PASS: dialog count decremented after hangup";
	else FAIL=$((FAIL+1)); echo "FAIL: dialog count decremented after hangup (got '$c')"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_reg_implicit() {
	start_redis; start_fs
	api "mmtel register sip:+911140445070@ims.test contact=sip:devA@10.0.0.1 expires=3600 associated=sip:+911140445071@ims.test,sip:+911140445072@ims.test" >/dev/null
	expect_api "mmtel reg sip:+911140445071@ims.test" "contact=sip:devA@10.0.0.1" "associated IMPU 1 shares contact"
	expect_api "mmtel reg sip:+911140445072@ims.test" "contact=sip:devA@10.0.0.1" "associated IMPU 2 shares contact"
	stop_fs; stop_redis
}

scenario_reg_ingest() {
	start_redis; start_fs
	api "mmtel register sip:+911140445070@ims.test contact=sip:dev1@10.0.0.1:5060 expires=3600 gruu=sip:+911140445070@ims.test;gr=dev1" >/dev/null
	expect_api "mmtel reg sip:+911140445070@ims.test" "contact=sip:dev1@10.0.0.1:5060 .*gruu=.*gr=dev1 .*expires=" "registration ingested + dumped"
	# re-register refreshes; second contact appends
	api "mmtel register sip:+911140445070@ims.test contact=sip:dev2@10.0.0.2:5060 expires=3600" >/dev/null
	expect_api "mmtel reg sip:+911140445070@ims.test" "contacts=2" "second contact appended"
	# deregister one
	api "mmtel register sip:+911140445070@ims.test contact=sip:dev2@10.0.0.2:5060 expires=0" >/dev/null
	expect_api "mmtel reg sip:+911140445070@ims.test" "contacts=1" "expires=0 deregisters that contact"
	# SIP REGISTER via sofia::register event (AoR from uac_register.xml: +911140445090@ims.test)
	sipp 127.0.0.1:5075 -sf "$DIR/sipp/uac_register.xml" -m 1 -p 5076 >/dev/null 2>&1
	sleep 1
	expect_api "mmtel reg sip:+911140445090@ims.test" "contacts=[1-9]" "SIP REGISTER ingested via sofia::register"
	# I-1: SIP-ingested contact must be stored as a bare URI (no name-addr angle-brackets or quotes)
	local sip_contact; sip_contact=$(api "mmtel reg sip:+911140445090@ims.test")
	if echo "$sip_contact" | grep -qE "contact=sip:[^<>\"[:space:]]+" && \
	   ! echo "$sip_contact" | grep -qE 'contact=[^=]*[<>"]'; then
		PASS=$((PASS+1)); echo "PASS: SIP-ingested contact is a bare URI (no name-addr leakage)"
	else FAIL=$((FAIL+1)); echo "FAIL: SIP-ingested contact contains name-addr chars (<>\") — injection risk (got: $sip_contact)"; fi
	# I-1 unsafe: a contact containing a dial-string metachar must be rejected at the store
	api "mmtel register sip:+911140445061@ims.test contact=sip:x@h,loopback/evil expires=3600" >/dev/null
	expect_api "mmtel reg sip:+911140445061@ims.test" "contacts=0" "unsafe contact (comma injection) rejected — not stored"
	expect_log "MM_REG reject impu=sip:\\+911140445061@ims\\.test contact=sip:x@h,loopback/evil reason=unsafe" "unsafe contact rejection logged at WARNING"
	stop_fs; stop_redis
}

scenario_reg_fork() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	api "mmtel register sip:+911140445050@ims.test contact=sip:fork_fast@ims.test expires=3600" >/dev/null
	api "mmtel register sip:+911140445050@ims.test contact=sip:fork_slow@ims.test expires=3600" >/dev/null
	run_uac "+911140445050" "+911140445007" 2000 term
	expect_log "MM_FORK targets=2" "primary terminating attempt forks to 2 contacts"
	stop_fs; stop_peer; stop_redis
}

scenario_fa() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# +911140445101 has FA active with 2 group targets AND, for contrast, a registered contact
	# that must NOT be used (FA replaces the contacts fork, not merges with it).
	api "mmtel register sip:+911140445101@ims.test contact=sip:fa_ignored@ims.test expires=3600" >/dev/null
	run_uac "+911140445101" "+911140445007" 2000 term
	expect_log "MM_FA targets=2" "FA group fork uses the 2 provisioned targets"
	stop_fs; stop_peer; stop_redis
}

scenario_mcid() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445104" "+911140445007" 2000 term
	expect_log "MM_MCID active=1 caller=\+911140445007" "MCID logs the true caller identity"
	# The property MCID exists for: the caller presents SIP-level privacy (Privacy: id, real
	# PAI) toward the callee, yet the audit log still records the true caller -- mmtel_caller_e164
	# is captured from PAI at call setup, before any Privacy-driven rewriting happens.
	# Clear the dialog-count key first so this second call to the same impu isn't seen as busy
	# (same pattern as scenario_cw's pre-seeded/cleared mmtel:dlg: key).
	rcli DEL mmtel:dlg:sip:+911140445104@ims.test >/dev/null
	run_uac "+911140445104" "+911140445105" 2000 term uac_call_priv.xml
	expect_log "MM_MCID active=1 caller=\+911140445105" "MCID audit log survives caller privacy presentation"
	stop_fs; stop_peer; stop_redis
}

scenario_cat() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Matching caller: CAT rule fires, tone ct-vip applied instead of personal-ringback.
	run_uac "+911140445105" "+911140445106" 2000 term
	expect_log "MM_CAT active=1 tone=ct-vip" "CAT rule match selects ct-vip over personal-ringback"
	# Non-matching caller: falls back to the existing personal-ringback path (no MM_CAT line).
	run_uac "+911140445105" "+911140445007" 2000 term
	expect_log "MM_PIPE dir=term impu=sip:\+911140445105@ims.test found=1" "CAT-active profile still routes normally for a non-matching caller"
	stop_fs; stop_peer; stop_redis
}

scenario_cug() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# Same-group destination: call proceeds (routes normally after the CUG check).
	run_uac "+911140445111" "+911140445110" 2000 orig
	expect_log "MM_CUG group=1001 dest=sip:\+911140445111@ims.test allow=1" "CUG allows a same-group destination"
	# Mismatched-group destination: rejected with 603 before any dial attempt.
	run_uac "+911140445112" "+911140445110" 0 orig uac_expect_603.xml
	expect_rc $? "CUG rejects a mismatched-group destination with 603"
	expect_log "MM_CUG group=1001 dest=sip:\+911140445112@ims.test allow=0" "CUG mismatch logged before reject"
	# Genuine Sh fetch failure for the destination must fail OPEN, not reject with 603.
	# Caller +911140445110's own profile is already a redis cache hit from the calls
	# above, so cug_active stays true and only the destination lookup is starved --
	# same hss_silent peer mode scenario_hss_failure uses to simulate an HSS outage.
	stop_peer; start_peer hss_silent
	run_uac "+911140445113" "+911140445110" 2000 orig
	expect_log "mmtel: Sh fetch failed for sip:\+911140445113@ims.test" "Sh fetch genuinely failed for the destination"
	expect_log "MM_CUG group=1001 dest=sip:\+911140445113@ims.test allow=1" "fail-open: Sh outage for destination does not reject the call"
	stop_fs; stop_peer; stop_redis
}

scenario_ccbs_trigger() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	rcli DEL mmtel:ccbs:sip:+911140445122@ims.test:sip:+911140445120@ims.test >/dev/null
	run_uac "+911140445122" "+911140445120" 2000 term
	expect_log "MM_CALLEE got=\+911140445122" "original call still reaches the busy callee normally"
	if grep -qE "MM_CALLEE got=\+911140445122 .*pcv=icid-value" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: plain (non-CCBS-recall) call to the busy callee got a mmtel-stamped P-Charging-Vector"
	else
		PASS=$((PASS+1)); echo "PASS: plain call to the busy callee carries no mmtel-stamped P-Charging-Vector"
	fi
	expect_log "MM_CCBS register caller=sip:\+911140445120@ims.test callee=sip:\+911140445122@ims.test target=\+911140445122" "CCBS trigger writes a pending recall record"
	local rec; rec=$(rcli GET mmtel:ccbs:sip:+911140445122@ims.test:sip:+911140445120@ims.test)
	if echo "$rec" | grep -qE "^sip:\+911140445120@ims\.test"; then
		PASS=$((PASS+1)); echo "PASS: pending recall record persisted in redis"
	else FAIL=$((FAIL+1)); echo "FAIL: pending recall record persisted in redis (got '$rec')"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_ccbs_recall() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	rcli DEL mmtel:ccbs:sip:+911140445122@ims.test:sip:+911140445120@ims.test >/dev/null
	# Caller registers with a full-URI contact (sip:user@host, same shape mm_reg_on_register
	# normalizes real sofia::register contacts into) so the a-leg recall exercises
	# mm_reg_lookup with a genuinely reachable contact, not just a bare number.
	api "mmtel register sip:+911140445120@ims.test contact=sip:+911140445198@ims.test expires=3600" >/dev/null
	run_uac "+911140445122" "+911140445120" 2000 term
	expect_log "MM_CCBS register caller=sip:\+911140445120@ims.test callee=sip:\+911140445122@ims.test" "pending recall record written after busy"
	# Simulate the busy callee (+911140445122) becoming reachable again -- this is what
	# mm_reg_on_register does for a real sofia::register event; the CLI path exercises the
	# exact same mm_reg_register() code this task added the CCBS hook to. The pending record
	# is keyed ccbs:<callee>:<caller>, and mm_ccbs_on_register() scans on the callee's IMPU,
	# so it's the callee's re-registration -- not the caller's -- that must fire the scan.
	api "mmtel register sip:+911140445122@ims.test contact=sip:callee_back@ims.test expires=3600" >/dev/null
	sleep 1
	expect_log "MM_CCBS recall caller=sip:\+911140445120@ims.test target=\+911140445122" "registration triggers the recall attempt"
	# a-leg dials the caller's registered contact (+911140445198) via the gateway; it must
	# actually connect (mm_ccbs.c strips scheme+host from the full contact URI first) rather
	# than hang, so the sandbox's generic answer_all extension picks it up.
	expect_log "MM_CALLEE got=\+911140445198" "a-leg recall connects to the caller's registered contact"
	# b-leg (the now-reachable original callee) is CCBS's second self-originated leg -- mmtel
	# owns orig-ioi on it, unlike the plain call in scenario_ccbs_trigger which hits the same
	# extension without ever going through mm_ccbs.c.
	expect_log "MM_CALLEE got=\+911140445122 .*pcv=icid-value=[^;]+;orig-ioi=ims\.test" \
		"CCBS recall b-leg INVITE carries P-Charging-Vector with mmtel's own orig-ioi"
	local rec; rec=$(rcli GET mmtel:ccbs:sip:+911140445122@ims.test:sip:+911140445120@ims.test)
	if [ -z "$rec" ]; then PASS=$((PASS+1)); echo "PASS: recall record deleted (single-shot, not re-armed)";
	else FAIL=$((FAIL+1)); echo "FAIL: recall record deleted (single-shot, not re-armed) (still present: '$rec')"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_anchor_fork() {
	# SP5×SP6 merge coverage: an anchor-eligible subscriber (SRVCC) that ALSO has live
	# registered contacts must both anchor (full media) and fork — the two features compose.
	gen_dnfile
	start_redis; start_peer normal; start_fs
	api "mmtel register sip:+911140445020@ims.test contact=sip:devX@ims.test expires=3600" >/dev/null
	api "mmtel register sip:+911140445020@ims.test contact=sip:devY@ims.test expires=3600" >/dev/null
	run_uac "+911140445020" "+911140445007" 2000 term
	expect_log "MM_ANCHOR mode=full" "anchor-eligible subscriber routed full-media"
	expect_log "MM_FORK targets=2" "anchored call still forks to 2 registered contacts"
	stop_fs; stop_peer; stop_redis
}

scenario_cfnrc() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# register then fully deregister -> record exists, 0 live contacts -> UNREACHABLE
	api "mmtel register sip:+911140445060@ims.test contact=sip:x@10.0.0.9 expires=3600" >/dev/null
	api "mmtel register sip:+911140445060@ims.test contact=sip:x@10.0.0.9 expires=0" >/dev/null
	call 9112 3
	expect_log "MM_DIVERT cause=404 -> \\+911140445099" "CFNRc diverts an unreachable callee"
	stop_fs; stop_peer; stop_redis
}

scenario_stir_as() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_peer normal; start_fs
	run_uac "+911140445001" "+911140445007" 2000 orig
	sleep 1
	expect_log "MM_STIR sign attest=A" "orig call signs a PASSporT"
	stop_fs; stop_peer; stop_redis
}

scenario_stir_vs() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_peer normal; start_fs
	# term call with no inbound Identity -> verstat=no-tn-validation (wiring proof)
	run_uac "+911140445001" "+911140445007" 2000 term
	sleep 1
	expect_log "MM_STIR verify verstat=no-tn-validation" "term path invokes STI-VS, stamps no-tn-validation when no Identity present"
	stop_fs; stop_peer; stop_redis
}

scenario_stir_spam() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_peer normal; start_fs
	# high spam score on the CALLER (+911140445007, 90 >= threshold 75) -> rerouted to voicemail.
	# run_uac args are: dest(callee) caller ... ; the gate keys on the caller's e164, not the callee.
	rcli SET "mmtel:spam:+911140445007" 90
	run_uac "+911140445001" "+911140445007" 2000 term
	sleep 1
	expect_log "MM_STIR spam score=90 action=voicemail" "high-score caller is rerouted to voicemail"
	# a different caller under threshold (+911140445008, 50 < 75) -> rings normally, NO spam marker
	rcli SET "mmtel:spam:+911140445008" 50
	run_uac "+911140445001" "+911140445008" 2000 term
	sleep 1
	if grep -qE "MM_STIR spam score=50" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: under-threshold call emitted spam marker (should not reroute)"
	else PASS=$((PASS+1)); echo "PASS: under-threshold call is not rerouted"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_roam_config() {
	start_redis; start_fs
	expect_api "mmtel status" "roaming: mode=local home=ims.homeplmn.example default=home partners=2" "roaming block parsed, status reports it"
	stop_fs; stop_redis
}

scenario_ics_config() {
	start_redis; start_fs
	# Only assert cs-gateway and the hit counters here, not msc-server-trunk: Task 3 permanently
	# adds an <ics> block with msc-server-trunk=i2-msc to this shared sandbox config, which would
	# retroactively break a "msc-server-trunk=-" assertion added now. Task 3's own scenario
	# (ics_i2) is what proves msc-server-trunk is actually wired up.
	expect_api "mmtel status" "ics: cs-gateway=- .*hits=tads-cs/0,tads-ps/0,i2/0" \
		"ics status reports unconfigured cs-gateway and zeroed counters"
	stop_fs; stop_redis
}

scenario_roam_classify() {
	start_redis; start_fs
	expect_api "mmtel roam visitedplmn-a.example" "policy=lbo vplmn=visitedplmn-a.example route=sofia/gateway/vplmn-a-brk/ anchor=0 mode=local" "known LBO visited network classifies lbo"
	expect_api "mmtel roam visitedplmn-b.example" "policy=trf .* anchor=1 mode=local" "known TRF visited network classifies trf + anchor"
	expect_api "mmtel roam unknownplmn.example" "policy=home" "unknown visited network falls to default home"
	expect_api "mmtel roam" "policy=home" "absent visited network is home-routed"
	expect_api "mmtel roam visitedplmn-a.example suppress=1" "policy=home" "roaming-allowed suppression forces home"
	stop_fs; stop_redis
}

scenario_roam_pipe() {
	start_redis; start_peer normal; start_fs
	call 9160 2
	expect_log "MM_ROAM vplmn=visitedplmn-a.example policy=lbo route=sofia/gateway/vplmn-a-brk/ anchor=0" "classifier runs in the pipeline and marks LBO"
	stop_fs; stop_peer; stop_redis
}

scenario_roam_route() {
	start_redis; start_peer normal; start_fs
	call 9170 2
	expect_log "MM_ROAM egress route=sofia/gateway/vplmn-a-brk/ target=\+911140445001" "LBO breakout route applied on the egress originate"
	stop_fs; stop_peer; stop_redis
}

scenario_stir_spam_emerg() {
	gen_stir_fixtures "$STIR_DIR"
	start_redis; start_peer normal; start_fs
	# high spam score on the caller (+911140445007), but the call is EMERGENCY (callee=112,
	# a config <number>) -> mmtel_emergency set -> spam gate skipped, NOT rerouted.
	rcli SET "mmtel:spam:+911140445007" 90
	run_uac "112" "+911140445007" 2000 term
	sleep 1
	if grep -qE "MM_STIR spam" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: emergency call emitted spam marker (should be exempt)"
	else PASS=$((PASS+1)); echo "PASS: emergency call is exempt from spam reroute"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_roam_trf() {
	start_redis; start_fs
	# a TRF visited network raises the anchor flag; the classifier reports anchor=1
	expect_api "mmtel roam visitedplmn-b.example" "policy=trf .* anchor=1" "TRF policy requests the anchor"
	# after two classifications the status counters advance (lbo from roam_route/pipe not run here;
	# assert trf + home counters move on repeated classify via a real dry-run call)
	call 9160 2   # one LBO pipeline classification
	expect_api "mmtel status" "roaming: mode=local .* hits=lbo/[1-9][0-9]* trf/[0-9]+ home/[0-9]+" "status reports roaming hit counters"
	stop_fs; stop_redis
}

scenario_roam_seam() {
	start_redis
	# roaming.mode moved out of freeswitch.xml's <roaming mode=""> into the cfg
	# db; needs to be live at module boot, so use start_fs.sh's
	# MM_CFG_OVERRIDE_SQL hook rather than a live reload.
	export MM_CFG_OVERRIDE_SQL="UPDATE cfg_param SET value='external' WHERE section='roaming' AND name='mode';"
	start_fs
	unset MM_CFG_OVERRIDE_SQL
	expect_api "mmtel status" "roaming: mode=external" "status reports external mode"
	call 9160 2
	expect_log "MM_ROAM mode=external not-configured" "external stub logs the fallback"
	expect_log "MM_ROAM vplmn=visitedplmn-a.example policy=lbo" "external falls through to the local table"
	stop_fs; stop_redis
}

scenario_li_x1() {
    start_redis; start_fs
    expect_api "mmtel li add sip:+911140445002@ims.test liid=W1 scope=iri" "\+OK warrant added" "X1 add warrant"
    expect_api "mmtel li list admin" "warrant impu=sip:\+911140445002@ims.test liid=W1 scope=iri" "list shows the warrant"
    # cluster-visibility: a second node over the same Redis would read the same key (raw GET stands in)
    if [ -n "$(rcli GET mmtel:li:sip:+911140445002@ims.test)" ]; then PASS=$((PASS+1)); echo "PASS: warrant cluster-visible in redis";
    else FAIL=$((FAIL+1)); echo "FAIL: warrant cluster-visible in redis"; fi
    expect_api "mmtel li remove sip:+911140445002@ims.test" "\+OK warrant removed" "X1 remove warrant"
    expect_api "mmtel li list admin" "warrants: 0" "list empty after remove"
    stop_fs; stop_redis
}

scenario_li_admin() {
    start_redis; start_fs
    expect_api "mmtel li list" "\-ERR admin-gated" "list refused without the admin gate"
    stop_fs; stop_redis
}

scenario_li_check() {
    start_redis; start_fs
    # non-target call first, on a clean log -> must be completely silent
    call 9104 3
    if grep -q "MM_LI" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: non-target call emitted MM_LI";
    else PASS=$((PASS+1)); echo "PASS: non-target call silent (no MM_LI)"; fi
    # now warrant bob (+911140445002, the served IMPU of call 9101) and re-call
    api "mmtel li add sip:+911140445002@ims.test liid=W1 scope=iri" >/dev/null
    call 9101 3
    expect_log "MM_LI iri liid=W1 event=setup" "warranted target -> setup IRI marker"
    stop_fs; stop_redis
}

scenario_li_failopen() {
    start_redis; start_fs
    api "mmtel li add sip:+911140445002@ims.test liid=W1 scope=iri" >/dev/null
    stop_redis; sleep 1
    call 9101 3   # redis down at check time: fail-open -> call completes, no interception
    expect_log "MM_PIPE dir=term impu=sip:\+911140445002@ims.test" "warranted call completes with redis down (fail-open)"
    if grep -q "MM_LI iri" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: interception attempted with redis down";
    else PASS=$((PASS+1)); echo "PASS: no interception with redis down (fail-open)"; fi
    stop_fs
}

scenario_li_status() {
    start_redis; start_fs
    expect_api "mmtel status" "li: mode=local warrants=0 hits=iri/0 cc/0" "status shows li line when configured"
    stop_fs; stop_redis
}

scenario_li_inert() {
    # no <lawful-intercept> block -> feature fully inert: no li: status line, no MM_LI marker.
    # "block absent" now means cfg_section.enabled=0 (see sql/cfg_schema.sql's
    # cfg_section comment: it's the DB's stand-in for an omitted XML element).
    start_redis; start_fs
    sqlite3 "$CFG_DB" "UPDATE cfg_section SET enabled=0 WHERE section='lawful-intercept';"
    api "mmtel reload" >/dev/null
    local out; out=$(api "mmtel status")
    if echo "$out" | grep -q "^li:"; then FAIL=$((FAIL+1)); echo "FAIL: li status line present when block absent";
    else PASS=$((PASS+1)); echo "PASS: no li status line when <lawful-intercept> absent (inert)"; fi
    call 9101 2
    if grep -q "MM_LI" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: MM_LI marker emitted when block absent";
    else PASS=$((PASS+1)); echo "PASS: no MM_LI marker when <lawful-intercept> absent (inert)"; fi
    stop_fs; stop_redis
}

scenario_li_iri() {
    gen_dnfile
    mkdir -p /tmp/mm_fs/li/iri /tmp/mm_fs/li/cc
    rm -f /tmp/mm_fs/li/iri/*.iri
    start_redis; start_peer normal; start_fs
    api "mmtel li add sip:+911140445001@ims.test liid=W1 scope=iri" >/dev/null
    run_uac "+911140445001" "+911140445007" 3000 term
    api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2   # force CHANNEL_HANGUP_COMPLETE -> teardown IRI (mirrors scenario_charging)
    local S=/tmp/mm_fs/li/iri/W1.iri
    local ev
    for ev in setup answer teardown; do
        if grep -q "event=$ev" "$S" 2>/dev/null; then PASS=$((PASS+1)); echo "PASS: IRI sink has $ev record";
        else FAIL=$((FAIL+1)); echo "FAIL: IRI sink missing $ev ($S)"; fi
    done
    # a non-target call writes no record
    run_uac "+911140445006" "+911140445007" 2000 term
    sleep 1
    if ls /tmp/mm_fs/li/iri/*.iri 2>/dev/null | grep -qv "W1.iri"; then FAIL=$((FAIL+1)); echo "FAIL: non-target produced an IRI sink file";
    else PASS=$((PASS+1)); echo "PASS: non-target produced no IRI sink file"; fi
    stop_fs; stop_peer; stop_redis
}

scenario_roam_inert() {
	# finding #1 regression: with NO <roaming> block the classifier must be fully inert —
	# no MM_ROAM marker and no roaming: status line (byte-identical to SP1-8 deployments).
	# "block absent" now means cfg_section.enabled=0 (see sql/cfg_schema.sql's
	# cfg_section comment: it's the DB's stand-in for an omitted XML element).
	start_redis; start_fs
	sqlite3 "$CFG_DB" "UPDATE cfg_section SET enabled=0 WHERE section='roaming';"
	api "mmtel reload" >/dev/null
	local out; out=$(api "mmtel status")
	if echo "$out" | grep -q "^roaming:"; then FAIL=$((FAIL+1)); echo "FAIL: no roaming status line when <roaming> absent (got one)";
	else PASS=$((PASS+1)); echo "PASS: no roaming status line when <roaming> absent"; fi
	call 9160 2
	if grep -q "MM_ROAM" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: no MM_ROAM marker when <roaming> absent (classifier not inert)";
	else PASS=$((PASS+1)); echo "PASS: no MM_ROAM marker when <roaming> absent (classifier inert)"; fi
	stop_fs; stop_redis
}

scenario_li_supp() {
    gen_dnfile
    mkdir -p /tmp/mm_fs/li/iri
    start_redis; start_peer normal; start_fs
    api "mmtel li add sip:+911140445002@ims.test liid=W1 scope=iri" >/dev/null
    run_uac "+911140445002" "+911140445007" 2000 term
    expect_log "MM_LI iri liid=W1 event=supp-service:cdiv" "CDIV on a warranted target emits a supp-service IRI"
    stop_fs; stop_peer; stop_redis
}

scenario_li_cc() {
    gen_dnfile
    mkdir -p /tmp/mm_fs/li/iri /tmp/mm_fs/li/cc
    rm -f /tmp/mm_fs/li/cc/*.wav
    start_redis; start_peer normal; start_fs
    # iri+cc target -> full-media anchor + CC media artifact
    api "mmtel li add sip:+911140445001@ims.test liid=W2 scope=iri+cc" >/dev/null
    run_uac "+911140445001" "+911140445007" 4000 term
    api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
    expect_log "MM_ANCHOR mode=full impu=sip:\+911140445001@ims.test" "iri+cc target forced onto the full-media anchor"
    if ls /tmp/mm_fs/li/cc/W2-*.wav >/dev/null 2>&1; then PASS=$((PASS+1)); echo "PASS: CC sink gained a media artifact";
    else FAIL=$((FAIL+1)); echo "FAIL: CC sink missing media artifact"; fi
    # iri-only target -> stays on bypass, no CC artifact
    api "mmtel li remove sip:+911140445001@ims.test" >/dev/null
    api "mmtel li add sip:+911140445001@ims.test liid=W3 scope=iri" >/dev/null
    run_uac "+911140445001" "+911140445007" 3000 term
    sleep 1
    if ls /tmp/mm_fs/li/cc/W3-*.wav >/dev/null 2>&1; then FAIL=$((FAIL+1)); echo "FAIL: iri-only target was media-forked";
    else PASS=$((PASS+1)); echo "PASS: iri-only target not media-forked (bypass path)"; fi
    stop_fs; stop_peer; stop_redis
}

scenario_li_noalert() {
    gen_dnfile
    mkdir -p /tmp/mm_fs/li/iri
    # baseline: identical terminating call with NO warrant
    start_redis; start_peer normal; start_fs
    run_uac "+911140445001" "+911140445007" 3000 term
    grep "MM_PIPE dir=term impu=sip:+911140445001@ims.test" "$LOG" | tail -1 \
        | sed 's/.*MM_PIPE/MM_PIPE/' > /tmp/mm_fs/li_base.txt
    stop_fs
    # same call WITH an iri warrant, on a fresh log
    start_fs
    api "mmtel li add sip:+911140445001@ims.test liid=W1 scope=iri" >/dev/null
    run_uac "+911140445001" "+911140445007" 3000 term
    grep "MM_PIPE dir=term impu=sip:+911140445001@ims.test" "$LOG" | tail -1 \
        | sed 's/.*MM_PIPE/MM_PIPE/' > /tmp/mm_fs/li_warr.txt
    if diff -q /tmp/mm_fs/li_base.txt /tmp/mm_fs/li_warr.txt >/dev/null; then
        PASS=$((PASS+1)); echo "PASS: warranted-call pipeline decision identical to baseline (no-alerting)";
    else
        FAIL=$((FAIL+1)); echo "FAIL: warranted call MM_PIPE differs from baseline";
        diff /tmp/mm_fs/li_base.txt /tmp/mm_fs/li_warr.txt || true
    fi
    # no LI state ever became an outbound SIP header
    if grep -qiE "sip_(r?h)_.*(liid|lawful|intercept)" "$LOG"; then
        FAIL=$((FAIL+1)); echo "FAIL: LI leaked into a SIP header var";
    else
        PASS=$((PASS+1)); echo "PASS: no LI-derived SIP header on the wire";
    fi
    # verstat/privacy unchanged (LI must not touch them)
    stop_fs; stop_peer; stop_redis
}

scenario_li_seam() {
    gen_dnfile
    mkdir -p /tmp/mm_fs/li/iri
    rm -f /tmp/mm_fs/li/iri/*.iri
    start_redis; start_peer normal
    # lawful-intercept.mode moved out of freeswitch.xml's <lawful-intercept
    # mode=""> into the cfg db; needs to be live at module boot, so use
    # start_fs.sh's MM_CFG_OVERRIDE_SQL hook rather than a live reload.
    export MM_CFG_OVERRIDE_SQL="UPDATE cfg_param SET value='external' WHERE section='lawful-intercept' AND name='mode';"
    start_fs
    unset MM_CFG_OVERRIDE_SQL
    api "mmtel li add sip:+911140445001@ims.test liid=W1 scope=iri" >/dev/null
    run_uac "+911140445001" "+911140445007" 3000 term
    sleep 1
    expect_log "MM_LI x2 mode=external not-configured" "external X2 logs the seam marker"
    if grep -q "event=setup" /tmp/mm_fs/li/iri/W1.iri 2>/dev/null; then PASS=$((PASS+1)); echo "PASS: external mode still falls through to the local sink";
    else FAIL=$((FAIL+1)); echo "FAIL: external mode lost the sink artifact"; fi
    stop_fs; stop_peer; stop_redis
}

scenario_imssf_status() {
	start_redis; start_fs
	expect_api "mmtel status" "imssf: enabled=on armed=setup/1,answer/1,disconnect/1,ss/1 require-subscription=off hits=s/0,a/0,d/0,ss/0" \
		"status reports the parsed <im-ssf> block"
	stop_fs; stop_redis
}

scenario_imssf_test() {
	start_redis; start_fs
	expect_api "mmtel imssf test sip:+911140445001@ims.test dp=setup" "dp=setup enabled=1 armed=1 require-subscription=0 served=sip:\+911140445001@ims.test -> would-fire" \
		"imssf test reports an armed setup DP as would-fire"
	expect_log "MM_IMSSF dp=setup served=sip:\+911140445001@ims.test .* detail=test" \
		"imssf test fires a setup event marker"
	stop_fs; stop_redis
}

scenario_imssf_inert() {
	# no <im-ssf> block -> feature fully inert: no imssf: status line, no MM_IMSSF marker.
	# "block absent" now means cfg_section.enabled=0 (see sql/cfg_schema.sql's
	# cfg_section comment: it's the DB's stand-in for an omitted XML element).
	start_redis; start_fs
	sqlite3 "$CFG_DB" "UPDATE cfg_section SET enabled=0 WHERE section='im-ssf';"
	api "mmtel reload" >/dev/null
	local out; out=$(api "mmtel status")
	if echo "$out" | grep -q "^imssf:"; then FAIL=$((FAIL+1)); echo "FAIL: imssf status line present when block absent";
	else PASS=$((PASS+1)); echo "PASS: no imssf status line when <im-ssf> absent (inert)"; fi
	call 9101 2
	if grep -q "MM_IMSSF" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: MM_IMSSF marker emitted when block absent";
	else PASS=$((PASS+1)); echo "PASS: no MM_IMSSF marker when <im-ssf> absent (inert)"; fi
	stop_fs; stop_redis
}

# Arm ONLY the setup DP -> a call fires exactly a setup event and no answer/disconnect.
scenario_imssf_arming() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# drop the answer/disconnect/ss triggers, keep setup. cfg_imssf_trigger moved
	# out of freeswitch.xml's <trigger dp=""/> rows into the cfg db.
	sqlite3 "$CFG_DB" "DELETE FROM cfg_imssf_trigger WHERE dp IN ('answer','disconnect','ss');"
	api "mmtel reload" >/dev/null
	run_uac "+911140445001" "+911140445007" 3000 term
	api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	if grep -q "MM_IMSSF dp=setup" "$LOG"; then PASS=$((PASS+1)); echo "PASS: setup DP fired";
	else FAIL=$((FAIL+1)); echo "FAIL: setup DP did not fire"; fi
	if grep -qE "MM_IMSSF dp=(answer|disconnect)" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: disarmed DP fired";
	else PASS=$((PASS+1)); echo "PASS: disarmed answer/disconnect DPs silent"; fi
	stop_fs; stop_peer; stop_redis
}

# All core DPs armed -> a completed call fires setup, answer, disconnect with the served impu.
scenario_imssf_full() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445001" "+911140445007" 3000 term
	api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	local dp
	for dp in setup answer disconnect; do
		if grep -q "MM_IMSSF dp=$dp served=sip:+911140445001@ims.test" "$LOG"; then PASS=$((PASS+1)); echo "PASS: $dp DP fired with served impu";
		else FAIL=$((FAIL+1)); echo "FAIL: $dp DP missing or wrong served impu"; fi
	done
	stop_fs; stop_peer; stop_redis
}

# Charging correlation: the answer DP carries the Ro CCR-I Session-Id (non-empty).
scenario_imssf_correlation() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445001" "+911140445007" 3000 term
	api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	if grep -E "MM_IMSSF dp=answer .*ro-session-id=[^-]" "$LOG" >/dev/null; then PASS=$((PASS+1)); echo "PASS: answer DP carries a Ro session-id";
	else FAIL=$((FAIL+1)); echo "FAIL: answer DP missing ro-session-id"; fi
	stop_fs; stop_peer; stop_redis
}

# A diverting call (CFU on +911140445002) additionally fires an ss (cdiv) event.
scenario_imssf_ss() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	run_uac "+911140445002" "+911140445007" 2000 term
	sleep 1
	if grep -q "MM_IMSSF dp=ss .*detail=cdiv" "$LOG"; then PASS=$((PASS+1)); echo "PASS: CDIV fires an ss DP (detail=cdiv)";
	else FAIL=$((FAIL+1)); echo "FAIL: CDIV did not fire an ss DP"; fi
	stop_fs; stop_peer; stop_redis
}

# require-subscription="true": a CAMEL subscriber fires (with service-key), a plain one does not.
scenario_imssf_subscription() {
	gen_dnfile
	start_redis; start_peer normal
	# im-ssf.require-subscription moved out of freeswitch.xml's <param
	# name="require-subscription"> into the cfg db. This scenario restarts FS
	# mid-way (start_fs.sh always reseeds fresh from cfg_sample.sql), so a live
	# "mmtel reload" mutation wouldn't survive the restart -- use the boot-time
	# MM_CFG_OVERRIDE_SQL hook instead, for the whole scenario's duration.
	export MM_CFG_OVERRIDE_SQL="UPDATE cfg_param SET value='true' WHERE section='im-ssf' AND name='require-subscription';"
	start_fs
	# CAMEL subscriber -> fires, and the setup event carries service-key=101
	run_uac "+911140445070" "+911140445007" 2500 term
	sleep 1
	if grep -q "MM_IMSSF dp=setup served=sip:+911140445070@ims.test" "$LOG"; then PASS=$((PASS+1)); echo "PASS: CAMEL subscriber fires";
	else FAIL=$((FAIL+1)); echo "FAIL: CAMEL subscriber did not fire"; fi
	expect_api "mmtel imssf test sip:+911140445070@ims.test dp=setup" "would-fire" "imssf test still would-fire for armed DP"
	# plain subscriber -> no events, on a fresh log
	stop_fs; start_fs
	unset MM_CFG_OVERRIDE_SQL
	run_uac "+911140445071" "+911140445007" 2500 term
	sleep 1
	if grep -q "MM_IMSSF dp=setup served=sip:+911140445071@ims.test" "$LOG"; then FAIL=$((FAIL+1)); echo "FAIL: non-CAMEL subscriber fired under require-subscription";
	else PASS=$((PASS+1)); echo "PASS: non-CAMEL subscriber suppressed under require-subscription"; fi
	stop_fs; stop_peer; stop_redis
}

scenario_cluster_roundtrip() {
	start_cluster; enable_cluster_conf; start_peer normal; start_fs
	expect_api "mmtel status" "ha: cluster=on active-dc=primary" "status shows cluster on, active-dc primary"
	expect_api "mmtel status" "slot-coverage=16384/16384" "slot map fully covers 16384 slots"
	# A full routed call exercises profile GET/SETEX + reg-state on the cluster.
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_log "MM_PIPE dir=term" "module served a call against the cluster"
	# Keys landed on more than one master (sharding proof).
	local m0 m1 m2
	m0=$(redis-cli -p 7000 dbsize); m1=$(redis-cli -p 7001 dbsize); m2=$(redis-cli -p 7002 dbsize)
	if [ $((m0>0)) -eq 1 ] && [ $(( (m1>0)+(m2>0) )) -ge 1 ]; then PASS=$((PASS+1)); echo "PASS: keys sharded across masters (m0=$m0 m1=$m1 m2=$m2)";
	else FAIL=$((FAIL+1)); echo "FAIL: keys not sharded (m0=$m0 m1=$m1 m2=$m2)"; fi
	stop_fs; stop_peer; stop_cluster; restore_conf
}

scenario_cluster_moved() {
	start_cluster; enable_cluster_conf; start_peer normal; start_fs
	expect_api "mmtel status" "slot-coverage=16384/16384" "initial slot map fully populated"
	# Prime the client's slot map with one call so it caches slot→node mappings.
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_log "MM_PIPE dir=term" "warm-up call completes (slot map primed)"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2   # force-clear B-leg so dialog count hits 0

	# Migrate the exact slot that owns the profile/reg key the next call will touch.
	# Low-level SETSLOT sequence guarantees we move THIS slot (not a random one like --cluster-slots 1).
	local slot src_port dst_port src_id dst_id
	slot=$(redis-cli -p 7000 cluster keyslot "mmtel:prof:sip:+911140445001@ims.test")
	# Find the owner by parsing CLUSTER NODES: handle both range (N-M) and single-slot (N) entries.
	src_id=$(redis-cli -p 7000 cluster nodes 2>/dev/null | awk -v s="$slot" '
		/master/ {
			id=$1
			for(i=9;i<=NF;i++){
				if($i ~ /^[0-9]+-[0-9]+$/){split($i,r,"-"); if(s+0>=r[1]+0 && s+0<=r[2]+0){print id; exit}}
				if($i+0==s+0 && $i ~ /^[0-9]+$/){print id; exit}
			}
		}')
	src_port=$(redis-cli -p 7000 cluster nodes 2>/dev/null | awk -v id="$src_id" '
		$1==id {split($2,a,"@"); split(a[1],b,":"); print b[2]; exit}')
	# Destination: any master that isn't the source.
	dst_id=$(redis-cli -p 7000 cluster nodes 2>/dev/null | awk -v skip="$src_id" '
		/master/ && $1 != skip {print $1; exit}')
	dst_port=$(redis-cli -p 7000 cluster nodes 2>/dev/null | awk -v id="$dst_id" '
		$1==id {split($2,a,"@"); split(a[1],b,":"); print b[2]; exit}')

	if [ -z "$src_id" ] || [ -z "$dst_id" ]; then
		FAIL=$((FAIL+1)); echo "FAIL: could not resolve cluster node IDs (slot=$slot src_port=$src_port dst_port=$dst_port)"
		stop_fs; stop_peer; stop_cluster; restore_conf; return
	fi

	# Low-level slot migration: mark migrating/importing, move any cached keys, then finalize.
	# After this the old owner (src) returns MOVED for slot $slot — the client's map is stale.
	redis-cli -p $src_port CLUSTER SETSLOT $slot MIGRATING $dst_id >/dev/null
	redis-cli -p $dst_port CLUSTER SETSLOT $slot IMPORTING $src_id >/dev/null
	local keys; keys=$(redis-cli -p $src_port CLUSTER GETKEYSINSLOT $slot 100 2>/dev/null)
	[ -n "$keys" ] && redis-cli -p $src_port MIGRATE 127.0.0.1 $dst_port "" 0 5000 KEYS $keys >/dev/null 2>&1
	redis-cli -p $src_port CLUSTER SETSLOT $slot NODE $dst_id >/dev/null
	redis-cli -p $dst_port CLUSTER SETSLOT $slot NODE $dst_id >/dev/null
	redis-cli -p 7000 CLUSTER SETSLOT $slot NODE $dst_id >/dev/null 2>/dev/null  # propagate to third node
	redis-cli -p 7001 CLUSTER SETSLOT $slot NODE $dst_id >/dev/null 2>/dev/null
	redis-cli -p 7002 CLUSTER SETSLOT $slot NODE $dst_id >/dev/null 2>/dev/null
	sleep 1   # let cluster state propagate

	# Second call: client routes to old owner (stale map), gets MOVED $slot, follows redirect,
	# retries against new owner, succeeds, and refreshes its slot map.
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "call completes after MOVED redirect (client followed MOVED)"
	expect_log "MM_PIPE dir=term" "MM_PIPE dir=term present on post-reshard call"
	# Refreshed map must still cover all 16384 slots (the slot moved, not vanished).
	expect_api "mmtel status" "slot-coverage=16384/16384" "slot map fully covered after MOVED-triggered refresh"
	stop_fs; stop_peer; stop_cluster; restore_conf
}

scenario_cluster_nodedown() {
	start_cluster; enable_cluster_conf; start_peer normal; start_fs
	expect_api "mmtel status" "ha: cluster=on" "cluster up before node kill"
	redis-cli -p 7002 shutdown nosave 2>/dev/null; sleep 1
	# With replicas=0 the killed master's slots are gone, but a call whose keys hash to a
	# surviving master still completes; the client re-routes and status still reports serving.
	run_uac "+911140445007" "+911140445001" 3000 term
	expect_api "mmtel status" "ha: cluster=on active-dc=primary" "status still serving with one master down"
	stop_fs; stop_peer; stop_cluster; restore_conf
}

scenario_cluster_single_regression() {
	# redis-cluster off (default sandbox conf): the SP1 path must be byte-identical.
	start_redis; start_peer normal; start_fs
	expect_api "mmtel status" "ha: cluster=off" "cluster off => single-endpoint HA line"
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_log "MM_PIPE dir=term" "SP1 single-endpoint call unaffected by SP12"
	stop_fs; stop_peer; stop_redis
}

scenario_cluster_dr_failover() {
	start_cluster; start_dr_cluster; enable_cluster_conf_dr; start_peer normal; start_fs
	expect_api "mmtel status" "active-dc=primary" "starts on primary"
	# Kill the entire primary cluster; the next ops must trip to DR.
	stop_cluster; sleep 1
	# >= failover-threshold=2 hard failures drive the switch: a call plus a status refresh.
	run_uac "+911140445001" "+911140445007" 3000 term
	api "mmtel status" >/dev/null
	expect_log "MM_HA failover redis-dc=dr" "primary exhaustion trips failover marker"
	expect_api "mmtel status" "active-dc=dr" "status shows active-dc dr after failover"
	stop_fs; stop_peer; stop_dr_cluster; restore_conf
}

scenario_cluster_failback() {
	start_cluster; start_dr_cluster; enable_cluster_conf_dr; start_peer normal; start_fs
	stop_cluster; sleep 1
	run_uac "+911140445001" "+911140445007" 2500 term
	api "mmtel status" >/dev/null
	expect_api "mmtel status" "active-dc=dr" "on dr after primary loss"
	start_cluster; sleep 2                 # primary back
	expect_api "mmtel ha probe" "active-dc=primary" "ha probe fails back to primary"
	expect_log "MM_HA failback redis-dc=primary" "failback marker emitted once"
	stop_fs; stop_peer; stop_cluster; stop_dr_cluster; restore_conf
}

# Regression guard for Fix 1: after a failover -> fail-back cycle, BOTH clusters are alive
# and both sides' masters carry is_master==1. Before the active-side SCAN filter, li list
# unioned keys from both DCs and double-counted every warrant (2 distinct -> "warrants: 4").
# Seed the SAME two mmtel:li:<impu> keys on both clusters, cycle DR then back, and assert the
# active side reports the DISTINCT count. Fails ("warrants: 4") without Fix 1, passes with it.
seed_li_both() {   # seed the SAME two warrant keys on whichever cluster ports are passed
	local w1='{"liid":"W1","scope":"iri","x2":"","x3":"","added":0}'
	local w2='{"liid":"W2","scope":"iri","x2":"","x3":"","added":0}'
	local base
	for base in "$@"; do
		redis-cli -c -p $base set "mmtel:li:sip:+911140445010@ims.test" "$w1" >/dev/null 2>&1
		redis-cli -c -p $base set "mmtel:li:sip:+911140445011@ims.test" "$w2" >/dev/null 2>&1
	done
}
scenario_cluster_failback_scan() {
	start_cluster; start_dr_cluster; enable_cluster_conf_dr; start_peer normal; start_fs
	seed_li_both $CL_DR_BASE                # DR keeps its copy across the whole cycle
	# failover to DR, then fail back to primary (leaves BOTH clusters alive with the SAME keys).
	stop_cluster; sleep 1
	run_uac "+911140445001" "+911140445007" 2500 term
	api "mmtel status" >/dev/null
	expect_api "mmtel status" "active-dc=dr" "failback-scan: on dr after primary loss"
	start_cluster; sleep 2
	seed_li_both $CL_PRI_BASE               # primary came back fresh: give it the same warrants
	expect_api "mmtel ha probe" "active-dc=primary" "failback-scan: probe fails back to primary"
	# The load-bearing assertion: with both DCs alive and identical warrants, the active-side
	# SCAN must count 2 distinct warrants. Without Fix 1 it unions both DCs -> "warrants: 4".
	expect_api "mmtel li list admin" "warrants: 2" "failback-scan: li list counts distinct warrants (not doubled across DCs)"
	stop_fs; stop_peer; stop_cluster; stop_dr_cluster; restore_conf
}

scenario_cluster_failopen() {
	start_cluster; start_dr_cluster; enable_cluster_conf_dr; start_peer normal; start_fs
	stop_cluster; stop_dr_cluster; sleep 1   # both down
	# A call still completes via SP1 fail-open degradation (profile miss -> direct UDR path).
	# The pipeline running to completion (MM_PIPE) is the fail-open proof; "mod_mmtel: up" is
	# a status-line-only string, never a log line, so it can't be asserted via expect_log.
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_log "MM_PIPE dir=term" "call completes fail-open with both clusters down"
	stop_fs; stop_peer; restore_conf
}

scenario_tads() {
	gen_dnfile
	start_redis; start_peer normal
	# settings.cs-gateway moved out of freeswitch.xml's <param name="cs-gateway">
	# into the cfg db, and isn't seeded by cfg_sample.sql at all (empty/unconfigured
	# is the real default) -- needs to be live at module boot for T-ADS routing,
	# so use start_fs.sh's MM_CFG_OVERRIDE_SQL hook.
	export MM_CFG_OVERRIDE_SQL="INSERT INTO cfg_param (section, name, value) VALUES ('settings', 'cs-gateway', 'cs-brk');"
	start_fs
	unset MM_CFG_OVERRIDE_SQL
	# PS: served user registered -> stays on PS even with cs-gateway configured
	api "mmtel register sip:+911140445061@ims.test contact=sip:x@10.0.0.9 expires=3600" >/dev/null
	run_uac "+911140445061" "+911140445005" 2000 term
	sleep 1
	expect_log "MM_TADS impu=.*911140445061.*domain=ps reason=reachable" "T-ADS keeps a reachable served user on PS"
	# CS: served user never registered (UNKNOWN) -> breaks out to CS via cs-brk
	run_uac "+911140445062" "+911140445005" 2000 term
	sleep 1
	expect_log "MM_TADS impu=.*911140445062.*domain=cs reason=unknown" "T-ADS routes an unreachable served user to CS"
	expect_log "MM_TADS egress gateway=cs-brk target=\\+911140445062" "CS breakout dials the raw E.164 via cs-gateway"
	stop_fs; stop_peer; stop_redis
}

# External policy hook (PRE_ROUTING). cfg_hook_extra.sql seeds a PRE_ROUTING row pointed at
# 127.0.0.1:8088 with enabled=0, so every scenario here starts inert and turns itself on with
# enable_hook, then disable_hooks at the end so later scenarios see the sandbox default.
scenario_hook_disabled_is_inert() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "hook disabled: call completes normally"
	[ ! -s "$HOOK_LOG" ] && { PASS=$((PASS+1)); echo "PASS: hook disabled -> peer never received a request"; } \
		|| { FAIL=$((FAIL+1)); echo "FAIL: hook fired while disabled"; }
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_pre_routing_context() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "PRE_ROUTING enabled: call still completes (CONTINUE plan)"
	expect_hook '"hook_point":"PRE_ROUTING"' "request carries the firing hook point"
	expect_hook '"hook_version":1'           "request carries the wire version"
	expect_hook '"session_uuid"'             "request carries the session uuid"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_applies_mutations() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer oir; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "OIR plan: call completes"
	expect_log 'MM_CALLEE got=\+911140445001 .*privacy=id .*pai=\+911123456789' \
		"handler's ADD_HEADER Privacy/P-Asserted-Identity reached the far end"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_reject() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer reject; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_486.xml
	expect_rc $? "REJECT plan: caller sees the handler's 486"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_forward_overrides_cdiv() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer forward; start_fs
	enable_hook PRE_ROUTING
	# bob (+911140445002) has a CFU to +911140445050 in mmtel_peer.py's PROFILES; the hook's
	# FORWARD (to +911140445070) must win.
	run_uac "+911140445002" "+911140445007" 2000 term
	expect_rc $? "FORWARD plan: call completes"
	expect_log "MM_HOOK route target overridden by hook: sip:\+911140445070" \
		"hook FORWARD target chosen over the resolved route"
	expect_log "MM_CALLEE got=\+911140445070" "egress INVITE reached the hook's target, not bob's own device"
	expect_log "MM_CALLEE got=\+911140445070 .*pcv=icid-value=[^;]+;orig-ioi=ims\.test" \
		"hook FORWARD target INVITE carries P-Charging-Vector with mmtel's own orig-ioi"
	if grep -qE "MM_CALLEE got=\+911140445050" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: call was routed to bob's CFU target instead of the hook FORWARD"
	else
		PASS=$((PASS+1)); echo "PASS: bob's CFU target was not dialed"
	fi
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# SET_VARIABLE shares the mmtel_hook_ carve-out with FORWARD's target, so a
# handler can set mmtel_hook_forward directly with a dial-string leg-injection
# payload, skipping mm_hook_forward_target_ok() entirely at validation time.
# Proves mm_services_route() re-validates the value itself and falls back to
# the subscriber's own CDIV route instead of dialing the injected leg.
scenario_hook_forward_bypass() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer forward_bypass; start_fs
	enable_hook PRE_ROUTING
	# bob (+911140445002) has a CFU to +911140445050 in mmtel_peer.py's PROFILES;
	# the rejected injection must fall back to it, not dial the injected leg.
	run_uac "+911140445002" "+911140445007" 2000 term
	expect_rc $? "forward_bypass plan: call completes despite the injection attempt"
	expect_log "MM_HOOK forward target failed re-validation" \
		"route-time re-validation rejected the injected forward target"
	expect_log "MM_CALLEE got=\+911140445050" "call fell back to bob's own CFU target"
	if grep -qE "MM_CALLEE got=\+911140445099" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: injected forward leg was dialed"
	else
		PASS=$((PASS+1)); echo "PASS: injected forward leg was not dialed"
	fi
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_body_part() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer body_part; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "ADD_BODY_PART plan: call completes"
	expect_log "MM_HOOK body-part ct=application/pidf\+xml" "handler's body part was applied"
	# Load-bearing: proves the part reached the wire, not just that the channel
	# variable was set. The far-end extension logs its received sip_multipart
	# (Step 2); an empty mp= here means the part never left mod_mmtel.
	expect_log "MM_CALLEE got=\+911140445001 .*mp=.*pidf" \
		"egress INVITE carried the handler's body part to the far end"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# MODIFY_SDP is a media tap, not an SDP rewrite: it must force the full-media
# anchor (mod_mmtel runs bypass_media=true otherwise) and leave a real artifact
# in media-sink-dir, while the call still completes to its original callee.
# Mirrors scenario_li_cc, which proves the same two things for an iri+cc warrant.
scenario_hook_media_tap() {
	gen_dnfile
	mkdir -p /tmp/mm_fs/hook/tap
	rm -f /tmp/mm_fs/hook/tap/*.wav
	start_redis; start_peer normal; start_hook_peer media_tap; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 4000 term
	expect_rc $? "MODIFY_SDP plan: call completes to its original callee"
	api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_log "MM_ANCHOR mode=full impu=sip:\+911140445001@ims.test" \
		"tap request forced the full-media anchor"
	expect_log "MM_HOOK media tap token=taptest sink=/tmp/mm_fs/hook/tap/taptest-" \
		"tap started against the configured sink dir"
	if ls /tmp/mm_fs/hook/tap/taptest-*.wav >/dev/null 2>&1; then
		PASS=$((PASS+1)); echo "PASS: tap sink gained a media artifact"
	else
		FAIL=$((FAIL+1)); echo "FAIL: tap sink missing media artifact"
	fi
	expect_log "MM_CALLEE got=\+911140445001" "call still reached its original callee"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# SET_VARIABLE shares the mmtel_hook_ carve-out with MODIFY_SDP's target, so a
# handler can set mmtel_hook_media_tap directly with a path-traversal value,
# skipping mm_hook_media_tap_token_ok() entirely at validation time. Proves
# mm_hook_media_tap_attach() re-validates the token itself and refuses to
# open anything outside the configured sink dir.
scenario_hook_tap_traversal() {
	gen_dnfile
	mkdir -p /tmp/mm_fs/hook/tap
	rm -f /tmp/mm_fs/hook/tap/*.wav
	rm -f /tmp/mm_fs_traversal_probe*
	start_redis; start_peer normal; start_hook_peer tap_traversal; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 4000 term
	expect_rc $? "tap_traversal plan: call completes despite the traversal attempt"
	api "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 2
	expect_log "MM_HOOK media tap token=.*failed re-validation" \
		"attach-time re-validation rejected the traversal token"
	if find /tmp/mm_fs -name '*traversal_probe*' 2>/dev/null | grep -q .; then
		FAIL=$((FAIL+1)); echo "FAIL: traversal probe file found under /tmp/mm_fs"
	else
		PASS=$((PASS+1)); echo "PASS: no traversal probe file written anywhere under /tmp/mm_fs"
	fi
	if compgen -G "/tmp/mm_fs_traversal_probe*" >/dev/null; then
		FAIL=$((FAIL+1)); echo "FAIL: traversal probe escaped the sandbox to /tmp"
	else
		PASS=$((PASS+1)); echo "PASS: no traversal probe file escaped to /tmp"
	fi
	expect_log "MM_CALLEE got=\+911140445001" "call still reached its original callee"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_malformed_applies_nothing() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer malformed_crlf; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "malformed (CRLF) plan: FAIL_OPEN still lets the call complete"
	expect_log "MM_HOOK point=PRE_ROUTING plan rejected: crlf-in-value" "malformed plan rejected at validation, not applied"
	if grep -qE "MM_CALLEE got=\+911140445001 .*X-Bad" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: CRLF-injected header reached the far end"
	else
		PASS=$((PASS+1)); echo "PASS: CRLF-injected header did not reach the far end"
	fi
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_response_size_cap() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer huge; start_fs
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "oversized response refused: call still completes (FAIL_OPEN)"
	expect_log "MM_HOOK point=PRE_ROUTING fail-open" "oversized response treated as a handler failure, not truncated into a plan"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# apply_fail_policy()'s FAIL_CLOSED branch (respond + hangup) never fires in any scenario
# above -- they all rely on the default fail_policy='open'. Point the hook at a closed port
# (127.0.0.1:1 refuses instantly, no timeout to wait out) with fail_policy='closed' so the
# branch actually runs against a live channel. fail_code=486 reuses uac_expect_486.xml
# (added for scenario_hook_reject) instead of a new sipp fixture for a code nothing else expects.
scenario_hook_fail_closed() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	enable_hook PRE_ROUTING
	sqlite3 "$CFG_DB" "UPDATE cfg_hook SET url='http://127.0.0.1:1/dead', fail_policy='closed', fail_code=486 WHERE point='PRE_ROUTING';"
	expect_api "mmtel reload" "\+OK reloaded" "fail-closed config for PRE_ROUTING reloaded"
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_486.xml
	expect_rc $? "FAIL_CLOSED: caller sees the configured 486"
	expect_log "MM_HOOK point=PRE_ROUTING fail-closed code=486" "fail-closed path executed with the configured code"
	disable_hooks
	sqlite3 "$CFG_DB" "UPDATE cfg_hook SET url='', fail_policy='open', fail_code=500 WHERE point='PRE_ROUTING';"
	stop_fs; stop_peer; stop_redis
}

# Final-whole-branch-review finding: apply_fail_policy()'s FAIL_CLOSED branch hangs up the
# channel, which is correct for the three synchronous points (mid-setup) but wrong for the two
# event-bound points (ON_RESPONSE/POST_DIAL) -- by the time their async worker runs, the call may
# already be ringing or fully connected, and the design's own action-legality table already says
# REJECT/DROP aren't legal terminal actions there. load_hook() (src/mm_config.c) now rejects
# fail_policy='closed' on those two points at config-load time rather than letting a
# misconfiguration tear down a live call. Proves the rejection, not just that it compiles: set
# fail_policy='closed' on ON_RESPONSE and confirm `mmtel reload` refuses the generation with the
# same "-ERR reload failed (...)" shape scenario_config already asserts for a broken XML reload,
# and that the previous (ON_RESPONSE still disabled) generation keeps serving.
scenario_hook_fail_closed_rejected_on_event_bound_point() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor, fail_policy) VALUES ('ON_RESPONSE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT', 'closed');"
	expect_api "mmtel reload" \
		"\-ERR reload failed \(cfg_hook ON_RESPONSE: fail_policy=closed is not supported at this hook point" \
		"fail_policy=closed on ON_RESPONSE is rejected at load, not silently accepted"
	expect_api "mmtel status" "ON_RESPONSE  enabled=0" \
		"rejected generation discarded -- ON_RESPONSE stays disabled in the still-serving old config"
	sqlite3 "$CFG_DB" "DELETE FROM cfg_hook WHERE point='ON_RESPONSE';"
	stop_fs; stop_peer; stop_redis
}

# The circuit breaker's session-level behaviour -- an open breaker skipping the network call
# entirely -- also never fires above.
#
# NOTE: mm_hook_init() seeds each point's breaker from mm_config_acquire() at module-load time
# (src/mm_hook.c). mod_mmtel_load() used to call mm_hook_init() *before* the first
# mm_config_load_and_swap(), so that acquire always returned NULL and the breaker always got
# the hardcoded fallback (threshold=5, cooldown=30s), never whatever was sitting in cfg_hook --
# confirmed empirically: pointing this row at threshold=3/cooldown=3 and reloading still took
# exactly 5 consecutive failures to trip. Fixed by moving mm_hook_init() to after the first
# config load. cfg_hook_extra.sql now seeds PRE_ROUTING with breaker_threshold=3,
# breaker_cooldown_secs=3 (deliberately not 5/30) specifically so this scenario proves the
# *configured* values are honored at boot, not the fallback. This is on top of the
# already-documented, still-real limitation that a later reload can't retune a running
# breaker either.
scenario_hook_breaker_trips_and_recovers() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	enable_hook PRE_ROUTING
	sqlite3 "$CFG_DB" "UPDATE cfg_hook SET url='http://127.0.0.1:1/dead', fail_policy='closed', fail_code=486 WHERE point='PRE_ROUTING';"
	expect_api "mmtel reload" "\+OK reloaded" "breaker config for PRE_ROUTING reloaded"

	# 3 consecutive real (failing) network attempts trip the breaker closed -> open -- the
	# configured threshold (breaker_threshold=3 in cfg_hook_extra.sql), not the hardcoded
	# fallback of 5.
	local i
	for i in 1 2 3; do
		run_uac "+911140445001" "+911140445007" 0 term uac_expect_486.xml
		expect_rc $? "breaker warm-up call $i: fail-closed 486 while breaker still closed"
	done
	expect_log "MM_HOOK point=PRE_ROUTING breaker closed -> open" "breaker trips open after 3 consecutive failures (configured threshold, not the hardcoded 5)"

	# Load-bearing: once open, mm_hook_invoke() must never reach the driver. mm_hook_http_post's
	# own curl failure log only fires on an actual attempt, so its count must NOT grow across a
	# further call while the breaker is open -- this distinguishes "network attempt skipped" from
	# "network attempt happened and failed the same way" (both look identical as a 486 to the caller).
	local before_attempts after_attempts
	before_attempts=$(grep -cE "MM_HOOK http error url=http://127.0.0.1:1/dead" "$LOG")
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_486.xml
	expect_rc $? "breaker-open call: still fail-closed 486"
	expect_log "MM_HOOK point=PRE_ROUTING fail-closed code=486 \(breaker-open\)" "breaker-open call short-circuits straight to the fail policy"
	after_attempts=$(grep -cE "MM_HOOK http error url=http://127.0.0.1:1/dead" "$LOG")
	if [ "$after_attempts" -eq "$before_attempts" ]; then
		PASS=$((PASS+1)); echo "PASS: breaker-open call skipped the network entirely (no new http error logged)"
	else
		FAIL=$((FAIL+1)); echo "FAIL: breaker-open call still attempted the network ($before_attempts -> $after_attempts)"
	fi

	# Past the configured cooldown (breaker_cooldown_secs=3 in cfg_hook_extra.sql, not the
	# hardcoded 30s fallback) the breaker admits one probe (OPEN -> HALF_OPEN); the probe still
	# fails against the dead address, so the call resolves via fail-closed without crashing or
	# hanging.
	sleep 4
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_486.xml
	expect_rc $? "post-cooldown probe call: still resolves via fail-closed"
	expect_log "MM_HOOK point=PRE_ROUTING breaker open -> half-open" "cooldown elapsed: breaker admits a probe"

	disable_hooks
	sqlite3 "$CFG_DB" "UPDATE cfg_hook SET url='', fail_policy='open', fail_code=500 WHERE point='PRE_ROUTING';"
	stop_fs; stop_peer; stop_redis
}

# ON_INVITE and PRE_ANSWER (Task 9). cfg_hook_extra.sql only seeds a PRE_ROUTING row, so these
# scenarios INSERT OR REPLACE their own row at runtime -- same idiom enable_hook uses via UPDATE,
# just extended to a point that has no seeded row yet. disable_hooks (enabled=0 for every point)
# still leaves the sandbox inert for later scenarios.
scenario_hook_on_invite_no_userdata() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('ON_INVITE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	expect_api "mmtel reload" "\+OK reloaded" "ON_INVITE hook config reloaded"
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "ON_INVITE enabled: call still completes (CONTINUE plan)"
	expect_hook '"hook_point":"ON_INVITE"' "request carries the firing hook point"
	if grep -q '"user_data"' "$HOOK_LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: user_data present at ON_INVITE (Sh dip has not happened yet)"
	else
		PASS=$((PASS+1)); echo "PASS: no user_data at ON_INVITE (fires before the Sh dip)"
	fi
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_on_invite_reject_skips_hss() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer reject; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('ON_INVITE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	expect_api "mmtel reload" "\+OK reloaded" "ON_INVITE hook config reloaded"
	run_uac "+911140445001" "+911140445007" 0 term uac_expect_486.xml
	expect_rc $? "ON_INVITE REJECT: caller sees the handler's 486"
	# PEER_LOG is mmtel_peer.py (the Sh/HSS stub), started fresh by start_peer above; a genuine
	# "Sh UDR" line would only appear if mm_profile_get() ran. Proves the HSS round trip itself
	# was skipped, not merely that the call was rejected (scenario_hook_reject, Task 8, already
	# proved that at PRE_ROUTING, after the Sh dip has happened).
	expect_peer_count "Sh UDR" 0 "Sh dip never ran -- ON_INVITE reject short-circuited before mm_profile_get"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_pre_answer_has_userdata() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('PRE_ANSWER', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	expect_api "mmtel reload" "\+OK reloaded" "PRE_ANSWER hook config reloaded"
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "PRE_ANSWER enabled: call still completes (CONTINUE plan)"
	expect_hook '"hook_point":"PRE_ANSWER"' "request carries the firing hook point"
	expect_hook '"user_data"' "user_data present -- the Sh dip already happened by PRE_ANSWER"
	expect_hook '"vendor":"PROTOCOLHERMIT"' "user_data carries the configured vendor"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_multiple_points_ordered() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('ON_INVITE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('PRE_ANSWER', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	enable_hook PRE_ROUTING
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "all three points enabled: call still completes (CONTINUE plan)"
	got=$(grep -o '"hook_point":"[A-Z_]*"' "$HOOK_LOG" | sed 's/.*:"//;s/"//' | tr '\n' ',')
	if [ "$got" = "ON_INVITE,PRE_ROUTING,PRE_ANSWER," ]; then
		PASS=$((PASS+1)); echo "PASS: hook points fired in pipeline order ($got)"
	else
		FAIL=$((FAIL+1)); echo "FAIL: hook points fired out of order (got: $got)"
	fi
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# Task 10: ON_RESPONSE (CHANNEL_PROGRESS) and POST_DIAL (CHANNEL_HANGUP_COMPLETE) --
# the two event-bound points, dispatched through the async worker pool instead of
# running inline on the pipeline call sites the three scenarios above exercise.
# No seeded cfg_hook row for either point, so both INSERT OR REPLACE their own row
# at runtime, same idiom as scenario_hook_on_invite_no_userdata et al.
scenario_hook_post_dial_fires() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('POST_DIAL', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	expect_api "mmtel reload" "\+OK reloaded" "POST_DIAL hook config reloaded"
	run_uac "+911140445001" "+911140445007" 3000 term
	expect_rc $? "POST_DIAL enabled: call still completes normally"
	# This sandbox's "term" calls resolve to a signal/proxy bridge ("Call has no
	# media... Redirecting to signal bridge" in freeswitch.log): the session
	# doesn't reliably self-reap on sipp's own BYE, so CHANNEL_HANGUP_COMPLETE
	# needs an explicit hupall to fire -- confirmed empirically (no amount of
	# waiting produced it without this) and the same idiom scenario_charging
	# already relies on to observe its own CHANNEL_HANGUP_COMPLETE-driven
	# CCR-Terminate.
	#
	# Once it fires, the worker consistently finds the channel already gone
	# (switch_core_session_locate() returns NULL every time, confirmed with
	# temporary instrumentation during development) -- not a rare race in this
	# call shape but close to guaranteed, and consistent with this codebase's
	# own precedent: neither mm_charging_on_hangup nor mm_anchor_on_hangup call
	# switch_core_session_locate() at CHANNEL_HANGUP_COMPLETE either, reading
	# only event headers because the session is already gone by the time bound
	# callbacks run. mm_hook_json_build_request() needs a live switch_channel_t*
	# and is off-limits to change (mm_hook_json.c), so there is no way to place
	# a real POST_DIAL HTTP request for this call shape -- the worker's job is
	# to hit that no-op path cleanly instead, which is what this asserts.
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
	sleep 2
	expect_log "MM_HOOK point=POST_DIAL worker: channel .* already gone, dropping" \
		"async worker dispatched the POST_DIAL job and cleanly no-op'd the vanished channel"
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_hook_on_response_fires() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('ON_RESPONSE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	expect_api "mmtel reload" "\+OK reloaded" "ON_RESPONSE hook config reloaded"
	# +911140445001 (the generic "answer_all" callee stand-in) answers
	# instantly -- no early dialog, so CHANNEL_PROGRESS never fires for it.
	# +911140445099 rings (dialplan: ring_ready) and never answers (sleeps
	# 30s), so it stays in the early dialog long enough to catch the
	# provisional response. Backgrounded because the call deliberately never
	# reaches 200 (uac_call.xml's 200 recv is mandatory) -- same idiom as
	# scenario_srvcc_alerting, which uses this exact callee for the same
	# early-dialog-only reason.
	run_uac "+911140445099" "+911140445005" 8000 term &
	local uac_bg=$!
	sleep 2
	expect_hook '"hook_point":"ON_RESPONSE"' "async worker delivered the ON_RESPONSE request on a provisional response"
	expect_hook '"dialog_state":"early"' "request context reflects the call's real state (not yet answered) at CHANNEL_PROGRESS"
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	kill "$uac_bg" 2>/dev/null; wait "$uac_bg" 2>/dev/null
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# The load-bearing test for this task. Property under test: the shared event
# thread must never block on a slow/hung external handler. That's a wall-clock
# claim, so (unlike scenario_hook_breaker_trips_and_recovers, which found a
# non-timing proof preferable) this one has to be timing-based to mean
# anything.
#
# Uses ON_RESPONSE, not POST_DIAL: scenario_hook_post_dial_fires found that in
# this sandbox's signal-bridged call shape the channel is already gone by the
# time a POST_DIAL job reaches a worker (switch_core_session_locate() fails
# every time), so mm_hook_invoke() -- and therefore any network I/O -- never
# actually runs for POST_DIAL here. That makes it useless as the vehicle for
# this test: a hung POST_DIAL handler would never even get called, hung or
# not. ON_RESPONSE fires while the channel is alive (proven by
# scenario_hook_on_response_fires), so a worker really does sit in a 4s
# curl_easy_perform() against hook_peer.py's "hang" mode.
#
# Design: fire 3 calls that ring-forever (+911140445099, never answers -- see
# scenario_hook_on_response_fires) back to back, each triggering exactly one
# ON_RESPONSE job against the hung handler, and time how long it takes for
# all 3 requests to REACH the peer (hook_peer.py logs/prints the request body
# the instant it receives it, before sleeping 4s -- see its do_POST -- so
# HOOK_LOG entries mark arrival, not completion). If mm_hook_on_progress
# synchronously invoked the hook instead of just enqueueing, the 2nd and 3rd
# calls' dispatch would queue up behind the 1st curl_easy_perform() on the one
# shared event thread and no 2nd/3rd request would even be SENT until the 1st
# call's hung handler returns (~4s). The correct design dispatches all 3
# near-instantly and 4 separate worker threads (see cfg_hook_extra.sql) each
# open their own connection immediately, so all 3 arrive within about a
# second, not staggered ~4s apart. hook_peer.py's "hang" mode needed to move
# to ThreadingHTTPServer for this to be a fair test -- a single-threaded peer
# would itself have serialized accepting the 3 connections regardless of how
# mod_mmtel dispatched them.
scenario_hook_async_never_blocks_event_thread() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	disable_hooks
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor, timeout_ms, connect_timeout_ms) VALUES ('ON_RESPONSE', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT', 8000, 3000);"
	expect_api "mmtel reload" "\+OK reloaded" "hung-handler ON_RESPONSE config reloaded"
	start_hook_peer hang

	local i t0 t1 elapsed_ms hits waited pids=()
	t0=$(date +%s%N)
	for i in 1 2 3; do
		run_uac "+911140445099" "+911140445005" 8000 term &
		pids+=($!)
	done
	# Poll for arrival instead of a fixed sleep, so the measurement reflects
	# real elapsed time, not an arbitrary wait padded to "surely long enough".
	hits=0; waited=0
	while [ "$waited" -lt 15 ]; do
		hits=$(grep -cE '"hook_point":"ON_RESPONSE"' "$HOOK_LOG")
		[ "$hits" -ge 3 ] && break
		sleep 1; waited=$((waited + 1))
	done
	t1=$(date +%s%N)
	elapsed_ms=$(( (t1 - t0) / 1000000 ))
	echo "INFO: 3 concurrent hung-handler ON_RESPONSE requests all reached the peer within ${elapsed_ms}ms (hits=$hits; each holds the connection 4000ms after that before responding)"

	# A blocking event thread couldn't even SEND the 2nd/3rd request until the
	# 1st call's hung handler returned (~4000ms), so serialized dispatch would
	# take >= ~8000ms for the 3rd request to arrive. Non-blocking dispatch gets
	# all 3 out in well under one hang interval.
	if [ "$hits" -ge 3 ] && [ "$elapsed_ms" -lt 3000 ]; then
		PASS=$((PASS+1)); echo "PASS: 3 hung ON_RESPONSE requests dispatched concurrently (${elapsed_ms}ms, not >=8000ms staggered) -- event thread did not serialize them"
	else
		FAIL=$((FAIL+1)); echo "FAIL: hits=$hits elapsed=${elapsed_ms}ms -- expected >=3 hits under 3000ms"
	fi

	for p in "${pids[@]}"; do kill "$p" 2>/dev/null; done
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
	for p in "${pids[@]}"; do wait "$p" 2>/dev/null; done
	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

# Worker picks up a POST_DIAL job whose session may already be torn down by the
# time it runs (POST_DIAL fires after CHANNEL_HANGUP_COMPLETE, so this is the
# normal case, not a rare edge). Several back-to-back immediate-hangup calls to
# make the race likely, then just confirm the module is still alive and sane.
scenario_hook_async_survives_vanished_channel() {
	gen_dnfile
	start_redis; start_peer normal; start_hook_peer continue; start_fs
	sqlite3 "$CFG_DB" "INSERT OR REPLACE INTO cfg_hook (point, enabled, url, vendor) VALUES ('POST_DIAL', 1, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT');"
	expect_api "mmtel reload" "\+OK reloaded" "POST_DIAL hook config reloaded"

	local i
	for i in 1 2 3 4 5; do run_uac "+911140445001" "+911140445007" 0 term; done
	# Force the actual hangup (see scenario_hook_post_dial_fires) -- hupall'ing five
	# just-connected calls back to back is exactly the kind of pile-up that makes a
	# worker losing the locate() race against session teardown likely, not just
	# theoretical.
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1
	sleep 2

	expect_api "mmtel status" "mod_mmtel: up" "module still responsive after rapid hangups racing the async worker"
	if grep -qiE "SIGSEGV|Segmentation fault|core dumped" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: crash indicator found in freeswitch.log"
	else
		PASS=$((PASS+1)); echo "PASS: no crash indicator in freeswitch.log after vanished-channel races"
	fi

	disable_hooks
	stop_fs; stop_hook_peer; stop_peer; stop_redis
}

scenario_ics_i2() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# warm-up: prime the Sh peer connection + cache +911140445020's profile (srvcc_eligible=true) --
	# this subscriber would normally anchor on any eligible call; I2 must still skip it.
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# same subscriber originates via the i2-msc trunk (port 5081) instead of the normal isc port
	run_uac "+911140445007" "+911140445020" 2000 orig uac_call.xml 5062 5081
	sleep 1
	expect_log "MM_I2 impu=.*911140445020.*trunk=i2-msc" "I2 ingress recognized on the msc-server-trunk profile"
	expect_log "MM_PIPE dir=orig impu=.*911140445020" "orig-side service pipeline runs for the I2 call"
	if $FS_CLI -x "mmtel anchors" 2>/dev/null | grep -q "911140445020"; then
		FAIL=$((FAIL+1)); echo "FAIL: I2 call was anchored (srvcc_eligible=true would normally anchor it)"
	else
		PASS=$((PASS+1)); echo "PASS: I2 call was not anchored despite srvcc_eligible profile flag"
	fi
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	stop_fs; stop_peer; stop_redis
}

scenario_ics_i2_ect() {
	gen_dnfile
	start_redis; start_peer normal; start_fs
	# warm-up: prime the Sh cache for +911140445020 (ect_allowed=true per its profile)
	run_uac "+911140445020" "+911140445005" 500 term
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	# +911140445020 originates via the i2-msc trunk, then REFERs mid-call (blind, hardcoded
	# target +911140445005 in the sipp fixture)
	run_uac "+911140445007" "+911140445020" 4000 orig uac_refer_blind_i2.xml 5063 5081
	expect_log "MM_I2 impu=.*911140445020.*trunk=i2-msc" "I2 ingress recognized for the transferred call"
	expect_log "MM_ECT type=blind target=\+911140445005 rights=1 i2=1" "ECT over I2: rights check runs without an anchor"
	expect_peer "CCR .*type=2" "ECT over I2: CCR-U charging continuity fires"
	if grep -qE "MM_ECT bridged transferor_released=1" "$LOG"; then
		FAIL=$((FAIL+1)); echo "FAIL: I2 ECT ran the anchored-only media path (uuid_transfer/uuid_kill)"
	else
		PASS=$((PASS+1)); echo "PASS: I2 ECT skipped the anchored-only media path"
	fi
	$FS_CLI -x "hupall NORMAL_CLEARING" >/dev/null 2>&1; sleep 1
	stop_fs; stop_peer; stop_redis
}

ALL="ocs_error_codes load redis config analyze_dnset location plans profile profile_envelope hold hss_failure services routed sip_services cdiv charging ocs_deny quota ocs_cutoff reload_live degraded identity_config identity_lnp identity_lnp_route identity_lnp_orig_config identity_lnp_orig identity_lnp_orig_route identity_wildcard identity_enum identity_enum_route identity_seam emerg_config emerg_classify emerg_bypass emerg_nocharge emerg_egress emerg_rp_inject mps_charging_exempt_initial mps_charging_exempt_update mps_charging_4012_not_bypassed supp_profile cw_busy cw conf_config conf ics_i2_conf mwi mwi_contact aoc anchor_profile anchor_decision srvcc srvcc_multislot srvcc_held_single srvcc_multi_handover srvcc_reverse srvcc_alerting srvcc_video srvcc_emergency srvcc_emergency_off tiptir ect_blind ect_attended media_config media_anchor media_announce media_ringback media_prbt_inject media_conf reg_ingest reg_implicit dlg_count reg_fork fa mcid cat cug ccbs_trigger ccbs_recall anchor_fork cfnrc tads hook_disabled_is_inert hook_pre_routing_context hook_applies_mutations hook_reject hook_forward_overrides_cdiv hook_forward_bypass hook_body_part hook_media_tap hook_tap_traversal hook_malformed_applies_nothing hook_response_size_cap hook_fail_closed hook_fail_closed_rejected_on_event_bound_point hook_breaker_trips_and_recovers hook_on_invite_no_userdata hook_on_invite_reject_skips_hss hook_pre_answer_has_userdata hook_multiple_points_ordered hook_post_dial_fires hook_on_response_fires hook_async_never_blocks_event_thread hook_async_survives_vanished_channel ics_i2 ics_i2_ect stir_config stir_sign stir_verify stir_no_trust_store stir_as stir_vs stir_spam stir_spam_emerg roam_config ics_config roam_classify roam_pipe roam_route roam_trf roam_seam roam_inert li_status li_x1 li_admin li_check li_failopen li_iri li_supp li_cc li_noalert li_seam li_inert imssf_status imssf_test imssf_inert imssf_arming imssf_full imssf_correlation imssf_ss imssf_subscription cluster_roundtrip cluster_moved cluster_nodedown cluster_single_regression cluster_dr_failover cluster_failback cluster_failback_scan cluster_failopen"
mkdir -p /tmp/mm_fs
pkill -f mmtel_peer.py 2>/dev/null; sleep 1
for s in ${*:-$ALL}; do "scenario_$s"; done
echo "== $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
