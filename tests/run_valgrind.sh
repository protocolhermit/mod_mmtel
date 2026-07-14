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

printf 'SEQUENTIAL\n+911140445001;+911140445007;4000;term\n' > /tmp/mm_fs/uac.csv
sipp 127.0.0.1:5080 -sf "$DIR/sipp/uac_call.xml" -inf /tmp/mm_fs/uac.csv \
	-m 1 -l 1 -timeout 120s -p 5061 >/dev/null 2>&1
sleep 4
# Unload mod_mmtel cleanly first so mod_mmtel_shutdown -> mm_redis_shutdown (redisFree) frees
# the pooled hiredis connection buffers; otherwise a plain "shutdown now" force-kills FS before
# module shutdown and those fixed connection sds buffers show as leaked under our own frames.
$FS_CLI -x "unload mod_mmtel"; sleep 2
$FS_CLI -x "fsctl shutdown now"
wait $FS
kill "$PEER" 2>/dev/null; sleep 2; kill -9 "$PEER" 2>/dev/null; wait "$PEER" 2>/dev/null || true
kill "$REDIS" 2>/dev/null

OFFENDING=$(awk '
/are (definitely|indirectly) lost/ { inrec = 1; rec = $0; next }
inrec && /(at|by) 0x/ { rec = rec "\n" $0; next }
inrec { if (rec !~ /fd_dict_new|os0dup_int|gnutls/ && rec ~ /mm_config|mm_redis|mm_analysis|mm_profile|mm_services|mm_charging|mod_mmtel/) print rec "\n"; inrec = 0; rec = "" }
END { if (inrec && rec !~ /fd_dict_new|os0dup_int|gnutls/ && rec ~ /mm_config|mm_redis|mm_analysis|mm_profile|mm_services|mm_charging|mod_mmtel/) print rec }
' "$VLOG")
if [ -n "$OFFENDING" ]; then
	echo "FAIL: leaks traced to mod_mmtel frames — see $VLOG"
	echo "$OFFENDING"
	exit 1
fi
echo "PASS: no mod_mmtel leaks"
