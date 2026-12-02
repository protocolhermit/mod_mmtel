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

import xcap
from common_policy import eval_ruleset
from fixtures import fixture_services


def ringset():
    services = fixture_services()
    complete = xcap.find(services, "ext:complete-distinctive-ringing")
    dr = xcap.find(complete, "ext:distinctive-ringing")
    return xcap.find(dr, "urn:ruleset")


def test_eval_ruleset_matches_exact_identity():
    actions = eval_ruleset(ringset(), "sip:+919876543210@ims.example")
    assert actions is not None
    assert xcap.text(xcap.find(actions, "ext:ringing-pattern")) == "vip-tone"


def test_eval_ruleset_falls_through_to_wildcard():
    actions = eval_ruleset(ringset(), "sip:+911111111111@ims.example")
    assert actions is not None
    assert xcap.text(xcap.find(actions, "ext:ringing-pattern")) == "default-tone"


def test_eval_ruleset_no_match():
    doc = '''<urn:ruleset xmlns:urn="urn:ietf:params:xml:ns:common-policy">
  <urn:rule id="only-one">
    <urn:conditions><urn:identity><urn:one id="sip:+10@x"/></urn:identity></urn:conditions>
    <urn:actions/>
  </urn:rule>
</urn:ruleset>'''
    ruleset = xcap.parse(doc)
    assert eval_ruleset(ruleset, "sip:+920@x") is None


def test_conditions_match_empty_conditions_is_unconditional():
    doc = '''<urn:ruleset xmlns:urn="urn:ietf:params:xml:ns:common-policy">
  <urn:rule id="always">
    <urn:conditions/>
    <urn:actions><tag>hit</tag></urn:actions>
  </urn:rule>
</urn:ruleset>'''
    ruleset = xcap.parse(doc)
    assert eval_ruleset(ruleset, "sip:+anything@x") is not None


def test_eval_ruleset_none_ruleset():
    assert eval_ruleset(None, "sip:+1@x") is None
