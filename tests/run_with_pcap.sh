#!/bin/bash
# Run integration scenarios one at a time, capturing a pcap per scenario.
# Usage: run_with_pcap.sh [-o OUTDIR] [scenario ...]     (default: all scenarios)
# Output: OUTDIR/<scenario>.pcap, OUTDIR/<scenario>.log, OUTDIR/SUMMARY.txt
# Needs tcpdump with CAP_NET_RAW (or run as root). Sandbox traffic is all on loopback.
DIR="$(cd "$(dirname "$0")" && pwd)"
OUT="/tmp/mm_pcap/$(date +%Y%m%d_%H%M%S)"
[ "${1:-}" = "-o" ] && { OUT="$2"; shift 2; }
# SIP (5060-5100), Diameter (3868/3869), policy-hook HTTP (8088), Redis (6390, cluster 7000-7102)
FILTER="${PCAP_FILTER:-(udp portrange 5060-5100) or (tcp port 3868 or 3869 or 8088 or 6390) or (tcp portrange 7000-7102)}"
mkdir -p "$OUT"
LIST="${*:-$(sed -n 's/^ALL="\(.*\)"$/\1/p' "$DIR/run_integration.sh")}"
: > "$OUT/SUMMARY.txt"; rc=0
for s in $LIST; do
	tcpdump -i lo -U -nn -w "$OUT/$s.pcap" "$FILTER" >/dev/null 2>&1 & TP=$!
	sleep 1
	"$DIR/run_integration.sh" "$s" > "$OUT/$s.log" 2>&1; r=$?
	sleep 1; kill "$TP" 2>/dev/null; wait "$TP" 2>/dev/null
	[ $r -ne 0 ] && rc=1
	printf '%-55s %s  (%s packets)\n' "$s" "$([ $r -eq 0 ] && echo PASS || echo FAIL)" \
		"$(tcpdump -nn -r "$OUT/$s.pcap" 2>/dev/null | wc -l)" | tee -a "$OUT/SUMMARY.txt"
done
echo "pcaps + logs in $OUT"; exit $rc
