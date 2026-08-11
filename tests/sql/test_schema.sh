#!/bin/sh
# Loads the schema and sample data into a scratch SQLite database and asserts
# the shape the C loader depends on. SQLite is the strictest portability check
# available without a server, and it is the engine the equivalence test uses.
set -e

DB=$(mktemp -u /tmp/na_schema_test.XXXXXX.db)
trap 'rm -f "$DB"' EXIT

sqlite3 "$DB" < sql/na_schema.sql
sqlite3 "$DB" < sql/na_sample.sql

check() {
	got=$(sqlite3 "$DB" "$2")
	if [ "$got" != "$3" ]; then
		echo "FAIL: $1 -- expected '$3', got '$got'" >&2
		exit 1
	fi
}

check "dn entries loaded"   "SELECT COUNT(*) FROM na_dn_entry;" "5"
check "plan rules loaded"   "SELECT COUNT(*) FROM na_plan_rule;" "9"
check "local falls back to global-dn" \
	"SELECT p2.name FROM na_plan p1 JOIN na_plan p2 ON p1.fallback_plan_id = p2.id WHERE p1.name='local';" \
	"global-dn"
check "global-dn is terminal" \
	"SELECT COUNT(*) FROM na_plan WHERE name='global-dn' AND fallback_plan_id IS NULL;" "1"
check "default dn-set resolves" \
	"SELECT d.name FROM na_config c JOIN na_dn_set d ON c.default_dn_set_id = d.id;" "default"
check "wildcard location rule sorts last" \
	"SELECT name FROM na_location_rule WHERE enabled=1 ORDER BY priority DESC, id LIMIT 1;" \
	"delhi-lte"
check "every dn-set has a plan" \
	"SELECT COUNT(*) FROM na_dn_set s LEFT JOIN na_plan p ON s.plan_id=p.id WHERE p.id IS NULL;" "0"
check "no dn entry is both pattern and range" \
	"SELECT COUNT(*) FROM na_dn_entry WHERE pattern IS NOT NULL AND range_start IS NOT NULL;" "0"
check "range entries carry both bounds" \
	"SELECT COUNT(*) FROM na_dn_entry WHERE match_type=3 AND (range_start IS NULL OR range_end IS NULL);" "0"
check "substitute rules carry a template" \
	"SELECT COUNT(*) FROM na_plan_rule WHERE match_mode=3 AND replace_tpl IS NULL;" "0"

echo "test_schema: all assertions passed"
