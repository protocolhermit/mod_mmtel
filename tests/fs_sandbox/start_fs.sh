#!/bin/bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
BASE=/tmp/mm_fs
CONF="${1:-$DIR/conf}"
mkdir -p $BASE/log $BASE/db $BASE/run $BASE/certs
[ -f $BASE/certs/cert.pem ] || "$DIR/gen_certs.sh"
cp "$DIR/freeDiameter.conf" $BASE/
export MMTEL_REDIS_PORT=6390
exec /usr/local/freeswitch/bin/freeswitch -nc -nonat \
  -conf "$CONF" -log $BASE/log -db $BASE/db -run $BASE/run
