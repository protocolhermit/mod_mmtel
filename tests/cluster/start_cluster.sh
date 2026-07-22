#!/bin/bash
# Bring up an N-master Redis Cluster on sequential ports for the SP12 sandbox.
# Usage: start_cluster.sh <base_port> <masters> <dir>   (e.g. start_cluster.sh 7000 3 /tmp/mm_fs/cl_primary)
# Stop:  start_cluster.sh stop <base_port> <masters>
set -u
CLI=redis-cli
SRV=redis-server

if [ "${1:-}" = "stop" ]; then
	base=$2; n=$3
	for i in $(seq 0 $((n-1))); do $CLI -p $((base+i)) shutdown nosave 2>/dev/null; done
	# Wait for each port to actually release so the next scenario can rebind (mirrors stop_redis).
	for i in $(seq 0 $((n-1))); do
		p=$((base+i))
		for _ in $(seq 1 40); do
			(exec 3<>/dev/tcp/127.0.0.1/$p) 2>/dev/null || break   # connect failed => port free
			exec 3>&- 3<&- 2>/dev/null
			sleep 0.1
		done
	done
	exit 0
fi

base=$1; n=$2; dir=$3
mkdir -p "$dir"
ports=""
for i in $(seq 0 $((n-1))); do
	p=$((base+i))
	$CLI -p $p shutdown nosave 2>/dev/null
	$SRV --port $p --cluster-enabled yes --cluster-config-file "$dir/nodes-$p.conf" \
	     --cluster-node-timeout 2000 --appendonly no --save '' \
	     --dir "$dir" >"$dir/redis-$p.log" 2>&1 &
	ports="$ports 127.0.0.1:$p"
done
sleep 1
# 0 replicas: pure 3-master cluster covering all 16384 slots.
yes yes | $CLI --cluster create $ports --cluster-replicas 0 >/dev/null 2>&1
# Wait for cluster_state:ok
for i in $(seq 1 20); do
	$CLI -p $base cluster info 2>/dev/null | grep -q 'cluster_state:ok' && exit 0
	sleep 0.5
done
echo "cluster did not reach ok state" >&2
exit 1
