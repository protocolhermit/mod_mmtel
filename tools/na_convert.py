#!/usr/bin/env python3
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

"""Convert a legacy mmtel.conf.xml <number-analysis> block into SQL INSERTs.

One-off migration tool. Every emitted priority is 0, so a converted config
behaves identically to the XML it came from -- with one deliberate exception:
every plan gets fallback_plan_id set to the 'global-dn' plan, closing the gap
where a DN-set member whose local plan matched no rule was left unclassified.

Usage: python3 tools/na_convert.py /etc/mmtel/mmtel.conf.xml > na_config.sql
"""
import sys
import datetime
import xml.etree.ElementTree as ET

GLOBAL_PLAN = "global-dn"
DIRECTION = {"both": 0, "calling": 1, "called": 2}
EXACT, PREFIX, RANGE, REGEX = 1, 2, 3, 4
MODE_FULL, MODE_REGEX, MODE_SUBST = 1, 2, 3


def q(v):
    """SQL literal: NULL, or a single-quoted string with quotes doubled."""
    if v is None:
        return "NULL"
    return "'" + str(v).replace("'", "''") + "'"


class Emitter:
    def __init__(self):
        self.lines = []
        self.ids = {}

    def next_id(self, table):
        self.ids[table] = self.ids.get(table, 0) + 1
        return self.ids[table]

    def add(self, sql):
        self.lines.append(sql)


def convert_plans(na, em):
    """Returns {plan_name: plan_id}. Must run first: dn-sets reference plans."""
    plan_ids = {}
    for plan in na.findall("plan"):
        name = plan.get("name")
        if not name:
            raise SystemExit("error: <plan> without a name attribute")
        plan_ids[name] = em.next_id("na_plan")

    if GLOBAL_PLAN not in plan_ids:
        raise SystemExit(
            "error: no <plan name='%s'> found; it is the fallback target "
            "and the plan used for non-members" % GLOBAL_PLAN)

    for name, pid in plan_ids.items():
        # Every plan falls back to global-dn; global-dn itself terminates.
        fb = "NULL" if name == GLOBAL_PLAN else str(plan_ids[GLOBAL_PLAN])
        em.add("INSERT INTO na_plan (id, name, fallback_plan_id) VALUES "
               "(%d, %s, %s);" % (pid, q(name), fb))

    for plan in na.findall("plan"):
        pid = plan_ids[plan.get("name")]
        for seq, rule in enumerate(plan.findall("rule"), start=1):
            match = rule.get("match")
            if not match:
                raise SystemExit("error: plan %s has a <rule> with no match"
                                 % plan.get("name"))
            replace = rule.get("replace")
            mode = MODE_SUBST if replace else MODE_REGEX
            direction = DIRECTION.get(rule.get("direction", "both"))
            if direction is None:
                raise SystemExit("error: unknown direction %r in plan %s"
                                 % (rule.get("direction"), plan.get("name")))
            em.add(
                "INSERT INTO na_plan_rule (id, plan_id, direction, match_mode, "
                "match_expr, replace_tpl, category, seq) VALUES "
                "(%d, %d, %d, %d, %s, %s, %s, %d);"
                % (em.next_id("na_plan_rule"), pid, direction, mode,
                   q(match), q(replace), q(rule.get("category")), seq))
    return plan_ids


def convert_dn_sets(na, em, plan_ids):
    """Returns {dn_set_name: dn_set_id}."""
    set_ids = {}
    sets = na.find("local-dn-sets")
    if sets is None:
        return set_ids

    for s in sets.findall("local-dn-set"):
        name = s.get("name")
        if not name:
            raise SystemExit("error: <local-dn-set> without a name")
        plan_name = s.get("plan", "local")
        if plan_name not in plan_ids:
            raise SystemExit("error: dn-set %s references unknown plan %s"
                             % (name, plan_name))
        sid = em.next_id("na_dn_set")
        set_ids[name] = sid
        em.add("INSERT INTO na_dn_set (id, name, plan_id) VALUES (%d, %s, %d);"
               % (sid, q(name), plan_ids[plan_name]))

        for dn in s.findall("dn"):
            emit_dn(em, sid, dn, name)
    return set_ids


def emit_dn(em, sid, dn, set_name):
    def row(mtype, pattern, rs, re_):
        em.add("INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern, "
               "range_start, range_end) VALUES (%d, %d, %d, %s, %s, %s);"
               % (em.next_id("na_dn_entry"), sid, mtype, q(pattern), q(rs), q(re_)))

    if dn.get("prefix"):
        row(PREFIX, dn.get("prefix"), None, None)
    if dn.get("number"):
        row(EXACT, dn.get("number"), None, None)
    if dn.get("range-start") and dn.get("range-end"):
        # Stored as bare digits: the loader converts with strtoull, which stops
        # at a leading '+' anyway.
        row(RANGE, None,
            dn.get("range-start").lstrip("+"), dn.get("range-end").lstrip("+"))
    if dn.get("file"):
        path = dn.get("file")
        try:
            with open(path) as fh:
                for line in fh:
                    line = line.strip()
                    if line:
                        row(EXACT, line, None, None)
        except IOError as exc:
            raise SystemExit("error: dn-set %s references unreadable file %s: %s"
                             % (set_name, path, exc))


def convert_location(na, em, set_ids):
    """Returns the default dn-set id, or None."""
    loc = na.find("location-resolution")
    if loc is None:
        return None

    for r in loc.findall("pani-rule"):
        atype = r.get("access-type")
        # The legacy attribute was an exact-match hash key; anchor it so the
        # new regex column means exactly what the old exact match meant.
        atype_re = "^%s$" % atype if atype else None
        em.add("INSERT INTO na_pani_rule (id, name, access_type_re, param, "
               "match_re, token_tpl) VALUES (%d, %s, %s, %s, %s, %s);"
               % (em.next_id("na_pani_rule"), q(atype or "any"), q(atype_re),
                  q(r.get("param")), q(r.get("match")), q(r.get("token"))))

    # token="*" becomes a NULL token_re at priority 0; specific tokens sit at
    # priority 10 so they are still tried first.
    for c in loc.findall("combine"):
        cs, tok, location = c.get("call-source"), c.get("token"), c.get("location")
        wildcard = (tok == "*")
        em.add("INSERT INTO na_location_rule (id, name, call_source_re, "
               "token_re, location, priority) VALUES (%d, %s, %s, %s, %s, %d);"
               % (em.next_id("na_location_rule"), q(location),
                  q("^%s$" % cs) if cs else "NULL",
                  "NULL" if wildcard else q("^%s$" % tok),
                  q(location), 0 if wildcard else 10))

    for m in loc.findall("map"):
        ds = m.get("dn-set")
        if ds not in set_ids:
            raise SystemExit("error: <map> references unknown dn-set %s" % ds)
        em.add("INSERT INTO na_location_map (id, location, dn_set_id) "
               "VALUES (%d, %s, %d);"
               % (em.next_id("na_location_map"), q(m.get("location")), set_ids[ds]))

    d = loc.find("default")
    if d is not None and d.get("dn-set"):
        ds = d.get("dn-set")
        if ds not in set_ids:
            raise SystemExit("error: <default> references unknown dn-set %s" % ds)
        return set_ids[ds]
    return None


def main(argv):
    if len(argv) != 2:
        sys.stderr.write(__doc__)
        return 2

    try:
        root = ET.parse(argv[1]).getroot()
    except ET.ParseError as exc:
        raise SystemExit("error: malformed XML in %s: %s" % (argv[1], exc))

    na = root.find(".//number-analysis")
    if na is None:
        raise SystemExit("error: no <number-analysis> block in %s" % argv[1])

    em = Emitter()
    plan_ids = convert_plans(na, em)
    set_ids = convert_dn_sets(na, em, plan_ids)
    default_id = convert_location(na, em, set_ids)

    now = datetime.datetime.now().strftime('%Y-%m-%d %H:%M:%S')
    em.add("INSERT INTO na_config (id, revision, default_dn_set_id, "
           "global_plan_id, updated_at) VALUES (1, 1, %s, %d, %s);"
           % (default_id if default_id else "NULL", plan_ids[GLOBAL_PLAN], q(now)))

    print("-- Generated by tools/na_convert.py from %s" % argv[1])
    for line in em.lines:
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
