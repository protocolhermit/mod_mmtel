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
from contract import CallContext
from fixtures import fixture_services
from usecases import build_billing_actions, build_oir_actions, build_ringing_actions, caller_sip_uri


def test_caller_sip_uri_prefers_pai_header():
    ctx = CallContext(
        caller_e164="+919876543210",
        served_impu="sip:+911123456789@ims.example",
        headers={"P-Asserted-Identity": "<sip:+919876543210@ims.example>"},
    )
    assert caller_sip_uri(ctx) == "sip:+919876543210@ims.example"


def test_caller_sip_uri_falls_back_to_e164_and_served_domain():
    ctx = CallContext(caller_e164="+919876543210", served_impu="sip:+911123456789@ims.example")
    assert caller_sip_uri(ctx) == "sip:+919876543210@ims.example"


def test_caller_sip_uri_default_domain_when_served_impu_has_no_at():
    ctx = CallContext(caller_e164="+10", served_impu="")
    assert caller_sip_uri(ctx) == "sip:+10@ims.example"


def test_caller_sip_uri_handles_malformed_pai_with_nested_brackets():
    ctx = CallContext(
        caller_e164="+919876543210",
        served_impu="sip:+911123456789@ims.example",
        headers={"P-Asserted-Identity": ">quirk<sip:+919876543210@ims.example>"},
    )
    assert caller_sip_uri(ctx) == "sip:+919876543210@ims.example"


def test_build_oir_actions_on_fixture():
    services = fixture_services()
    ctx = CallContext(
        caller_e164="+919876543210",
        served_impu="sip:+911123456789@ims.example",
        headers={"P-Asserted-Identity": "<sip:+919876543210@ims.example>"},
    )
    actions = build_oir_actions(services, ctx)
    assert len(actions) == 4
    assert actions[0] == {"type": "MODIFY_HEADER", "name": "From",
                           "value": '"Anonymous" <sip:anonymous@anonymous.invalid>'}
    assert actions[1] == {"type": "ADD_HEADER", "name": "P-Asserted-Identity",
                           "value": "<sip:+919876543210@ims.example>"}
    assert actions[2] == {"type": "ADD_HEADER", "name": "Privacy", "value": "id"}
    assert actions[3] == {"type": "EXPORT_VARIABLE", "key": "cdr_custom_oir", "value": "1"}


def test_build_oir_actions_inactive_produces_nothing():
    doc = '''<xcap:MMTelServices xmlns:xcap="http://uri.etsi.org/ngn/params/xml/simservs/xcap">
  <xcap:complete-originating-identity-restriction>
    <xcap:originating-identity-presentation-restriction active="false">
      <xcap:default-behaviour>presentation-restricted</xcap:default-behaviour>
    </xcap:originating-identity-presentation-restriction>
  </xcap:complete-originating-identity-restriction>
</xcap:MMTelServices>'''
    services = xcap.parse(doc)
    assert build_oir_actions(services, CallContext()) == []


def test_build_billing_actions_on_fixture_skips_placeholder():
    services = fixture_services()
    actions = build_billing_actions(services)
    assert len(actions) == 3
    by_key = {a["key"]: a["value"] for a in actions}
    assert by_key == {
        "cdr_billing_first_level_bill_group": "VIP",
        "cdr_billing_second_level_bill_group": "GOLD",
        "cdr_billing_call_source_code": "CS01",
    }
    assert all(a["type"] == "EXPORT_VARIABLE" for a in actions)


def test_build_ringing_actions_matches_vip_caller():
    services = fixture_services()
    ctx = CallContext(caller_e164="+919876543210", served_impu="sip:x@ims.example")
    actions = build_ringing_actions(services, ctx)
    assert actions == [{"type": "ADD_HEADER", "name": "Alert-Info",
                         "value": "<urn:alert:service:vip-tone>"}]


def test_build_ringing_actions_falls_back_to_default_tone():
    services = fixture_services()
    ctx = CallContext(caller_e164="+911111111111", served_impu="sip:x@ims.example")
    actions = build_ringing_actions(services, ctx)
    assert actions == [{"type": "ADD_HEADER", "name": "Alert-Info",
                         "value": "<urn:alert:service:default-tone>"}]
