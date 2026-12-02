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

set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$DIR/../.." && pwd)"
BASE=/tmp/mm_fs
CONF="${1:-$DIR/conf}"
mkdir -p $BASE/log $BASE/db $BASE/run $BASE/certs $BASE/li/iri $BASE/li/cc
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
# cfg_sample.sql hardcodes bypass-charging-deny=true, but the code's actual
# default when the row is absent is off (mm_config.c: mm_cfg_bool(..., 0)).
# The MPS-charging-exemption scenarios need the sandbox to start at that real
# default (off) so their "flag off" baseline is meaningful; enable_mps_charging_bypass
# flips it to true for the tests that specifically exercise the opt-in.
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='false' WHERE section='priority' AND name='bypass-charging-deny';"
# cfg_sample.sql hardcodes eatf=false, but the SRVCC-emergency (EATF) scenarios
# were written assuming the sandbox's old XML default was eatf=true (see the
# eatf sed in scenario_srvcc_emergency_off, which flips true->false live) --
# without this, mod_mmtel.c's E-STN-SR trigger stays gated off entirely.
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='true' WHERE section='settings' AND name='eatf';"
# cfg_sample.sql's STIR rows point at /etc/mmtel/stir/*, a production path that
# doesn't exist on a dev/CI box. The stir_* integration scenarios generate their
# own AS/VS fixtures under $STIR_DIR (default $BASE/stir, see gen_stir_fixtures
# in run_integration.sh) — repoint the DB rows there so the module actually
# loads a signing key and trusts the right CA.
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='${STIR_DIR:-$BASE/stir}/leaf.key' WHERE section='stir' AND name='as.signing-key';
	 UPDATE cfg_param SET value='${STIR_DIR:-$BASE/stir}/ca_dir'  WHERE section='stir' AND name='vs.trust-store';
	 UPDATE cfg_stir_cert SET file='${STIR_DIR:-$BASE/stir}/leaf.pem' WHERE x5u='https://cert.operator.net/leaf.pem';"
# Same story for lawful-intercept's iri-sink/cc-sink: cfg_sample.sql points at
# /var/lib/mmtel/li/{iri,cc}, a production path not writable on a dev/CI box.
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='$BASE/li/iri' WHERE section='lawful-intercept' AND name='iri-sink';
	 UPDATE cfg_param SET value='$BASE/li/cc'  WHERE section='lawful-intercept' AND name='cc-sink';"
# cfg_sample.sql's reverse-stn/e-stn-sr values (+99RSTN/+99ESTN) don't match
# the sandbox dialplan's hardcoded reverse_stn/e_stn_sr trigger extensions
# (+99RSRVCC/+99ESRVCC, see conf/freeswitch.xml) or the srvcc_reverse/
# srvcc_estnsr sipp fixtures that dial them -- the dialplan just routes the
# call into mmtel_inbound, which then checks the *live cfg* value to decide
# whether to actually treat it as a handover trigger. Align the two.
sqlite3 "$CFG_DB" \
	"UPDATE cfg_param SET value='sip:+99RSRVCC@ims.test' WHERE section='settings' AND name='reverse-stn';
	 UPDATE cfg_param SET value='sip:+99ESRVCC@ims.test' WHERE section='settings' AND name='e-stn-sr';"
# Sandbox-only: cfg_sample.sql ships ICS disabled (it mirrors the ICS-less legacy
# XML fixture). The ics_i2* integration scenarios need it on with a trunk name.
sqlite3 "$CFG_DB" < "$REPO/tests/fs_sandbox/cfg_ics_extra.sql"
sqlite3 "$CFG_DB" < "$REPO/tests/fs_sandbox/cfg_hook_extra.sql"
# Escape hatch for scenarios that need a config value live at module boot
# (e.g. resolve/roaming mode=external) -- there's no hook between seeding and
# exec'ing FreeSWITCH otherwise, since this script always reseeds from scratch.
[ -n "${MM_CFG_OVERRIDE_SQL:-}" ] && sqlite3 "$CFG_DB" "$MM_CFG_OVERRIDE_SQL"

exec /usr/local/freeswitch/bin/freeswitch -nc -nonat \
  -conf "$CONF" -log $BASE/log -db $BASE/db -run $BASE/run
