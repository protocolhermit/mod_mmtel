#!/bin/bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
BASE=/tmp/mm_fs
CONF="${1:-$DIR/conf}"
mkdir -p $BASE/log $BASE/db $BASE/run $BASE/certs
[ -f $BASE/certs/cert.pem ] || "$DIR/gen_certs.sh"
cp "$DIR/freeDiameter.conf" $BASE/
export MMTEL_REDIS_PORT=6390

# --- Seed the number-analysis database ---------------------------------------
# mod_mmtel now reads number analysis from SQL, not from freeswitch.xml, so the
# sandbox builds its own database here. Seeding at startup keeps the sandbox
# self-contained: no test has to run first, and the sipp scenarios that depend
# on the delhi dn-set work on a clean machine.
NA_DB=$BASE/db/mmtel_na.db
NA_DNFILE=$BASE/dn_delhi.txt

# na_convert.py treats an unreadable dn file= as fatal, so make sure the file
# the fixture references exists. run_integration.sh overwrites it with 100k
# entries for its scale runs; a small default is enough for a bare sandbox.
[ -s "$NA_DNFILE" ] || printf '+911140441111\n+911140442222\n' > "$NA_DNFILE"

rm -f "$NA_DB"
python3 "$REPO/tools/na_convert.py" "$DIR/na_legacy.xml" > $BASE/na_seed.sql
sqlite3 "$NA_DB" < "$REPO/sql/na_schema.sql"
# One transaction: the converter emits a plain INSERT per DN and the scale run's
# dn file is 100k lines, which is minutes of work as individual commits.
{ echo "BEGIN;"; cat $BASE/na_seed.sql; echo "COMMIT;"; } | sqlite3 "$NA_DB"

# Metadata for the exact-match Delhi number, so mmtel_meta_* has something to
# exercise end to end. The legacy XML format cannot express this.
sqlite3 "$NA_DB" "INSERT INTO na_dn_entry_attr (entry_id, akey, avalue)
  SELECT id, 'operator', 'airtel' FROM na_dn_entry WHERE pattern = '+911140449999'
  UNION ALL
  SELECT id, 'billing_zone', 'metro' FROM na_dn_entry WHERE pattern = '+911140449999';"

echo "start_fs: seeded $NA_DB ($(sqlite3 "$NA_DB" 'SELECT COUNT(*) FROM na_dn_entry;') dn entries)"

# --- Seed the module configuration database -----------------------------------
CFG_DB=$BASE/db/mmtel_cfg.db
rm -f "$CFG_DB"
sqlite3 "$CFG_DB" < "$REPO/sql/cfg_schema.sql"
sqlite3 "$CFG_DB" < "$REPO/sql/cfg_sample.sql"
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='scscf' WHERE section='settings' AND name='scscf-gateway';"
# Sandbox-only: cfg_sample.sql ships ICS disabled (it mirrors the ICS-less legacy
# XML fixture). The ics_i2* integration scenarios need it on with a trunk name.
sqlite3 "$CFG_DB" < "$REPO/tests/fs_sandbox/cfg_ics_extra.sql"
sqlite3 "$CFG_DB" < "$REPO/tests/fs_sandbox/cfg_hook_extra.sql"

exec /usr/local/freeswitch/bin/freeswitch -nc -nonat \
  -conf "$CONF" -log $BASE/log -db $BASE/db -run $BASE/run
