#!/bin/bash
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

redis-server --port 6390 --save '' --appendonly no >/tmp/mm_fs/redis.log 2>&1 & REDIS=$!
"$VENV/bin/python" "$DIR/peer/mmtel_peer.py" normal >/tmp/mm_fs/peer.log 2>&1 & PEER=$!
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
kill "$REDIS" 2>/dev/null
"$DIR/cluster/start_cluster.sh" stop 7000 3 2>/dev/null
"$DIR/cluster/start_cluster.sh" stop 7100 3 2>/dev/null
[ -f "$VG_CONF.vgsave" ] && mv "$VG_CONF.vgsave" "$VG_CONF"

OFFENDING=$(awk '
/are (definitely|indirectly) lost/ { inrec = 1; rec = $0; next }
inrec && /(at|by) 0x/ { rec = rec "\n" $0; next }
inrec { if (rec !~ /fd_dict_new|os0dup_int|gnutls/ && rec ~ /mm_config|mm_redis|mm_analysis|mm_profile|mm_resolve|mm_services|mm_charging|mm_anchor|mm_transfer|mm_reg|mm_emerg|mm_stir|mm_roam|mm_li|mod_mmtel|switch_hashtable_first_iter/) print rec "\n"; inrec = 0; rec = "" }
END { if (inrec && rec !~ /fd_dict_new|os0dup_int|gnutls/ && rec ~ /mm_config|mm_redis|mm_analysis|mm_profile|mm_resolve|mm_services|mm_charging|mm_anchor|mm_transfer|mm_reg|mm_emerg|mm_stir|mm_roam|mm_li|mod_mmtel|switch_hashtable_first_iter/) print rec }
' "$VLOG")
if [ -n "$OFFENDING" ]; then
	echo "FAIL: leaks traced to mod_mmtel frames — see $VLOG"
	echo "$OFFENDING"
	exit 1
fi
echo "PASS: no mod_mmtel leaks"
