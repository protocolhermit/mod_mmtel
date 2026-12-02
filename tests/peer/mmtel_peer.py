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

"""Scripted HSS/OCS test peer for mod_mmtel integration tests.

Usage: mmtel_peer.py [normal|short_grant|ocs_deny|ocs_deny_update|hss_silent|hss_error|
                       ocs_silent_initial|ocs_silent_update|ocs_5003|ocs_busy]
"""
import logging
import signal
import sys
import threading

from diameter.message.constants import (
    APP_3GPP_SH, APP_DIAMETER_CREDIT_CONTROL_APPLICATION,
    E_RESULT_CODE_DIAMETER_SUCCESS, VENDOR_TGPP)
from diameter.message.avp.grouped import (
    GrantedServiceUnit, MultipleServicesCreditControl, CostInformation, UnitValue)
from diameter.node import Node
from diameter.node.application import SimpleThreadingApplication

logging.basicConfig(level=logging.INFO)
MODE = sys.argv[1] if len(sys.argv) > 1 else "normal"


def simservs(call_source, extra=""):
    return (f"<simservs><call-source>{call_source}</call-source>{extra}</simservs>").encode()


PROFILES = {
    "sip:+911140445001@ims.test": simservs("csDelhi"),
    "sip:+911140445002@ims.test": simservs(
        "csDelhi",
        '<communication-diversion active="true">'
        '<rule id="cfu"><conditions/><target>sip:+911140445050@ims.test</target></rule>'
        '</communication-diversion>'),
    "sip:+911140445003@ims.test": simservs(
        "csDelhi",
        '<communication-diversion active="true">'
        '<rule id="cfb"><conditions><busy/></conditions><target>sip:+911140445051@ims.test</target></rule>'
        '</communication-diversion>'),
    "sip:+911140445006@ims.test": simservs(
        "csDelhi",
        '<communication-diversion active="true">'
        '<rule id="cfnr"><conditions><no-answer/></conditions><target>sip:+911140445052@ims.test</target>'
        '<no-reply-timer>6</no-reply-timer></rule>'
        '</communication-diversion>'),
    "sip:+911140445004@ims.test": simservs(
        "csDelhi",
        '<incoming-communication-barring active="true">'
        '<rule><conditions><anonymous/></conditions></rule>'
        '<rule><conditions><match>^\\+91120</match></conditions></rule>'
        '</incoming-communication-barring>'),
    "sip:+911140445005@ims.test": simservs(
        "csMumbai",
        '<originating-identity-presentation-restriction active="true">'
        '<default-behaviour>presentation-restricted</default-behaviour>'
        '</originating-identity-presentation-restriction>'
        '<outgoing-communication-barring active="true">'
        '<rule><conditions><category>international</category></conditions></rule>'
        '</outgoing-communication-barring>'),
    "sip:+911140445010@ims.test": simservs(
        "csDelhi",
        '<communication-waiting active="true"/>'
        '<advice-of-charge active="true"><type>all</type></advice-of-charge>'),
    "sip:+911140445011@ims.test": simservs(
        "csDelhi",
        '<communication-waiting active="true"/>'
        '<communication-diversion active="true">'
        '<rule id="cfb"><conditions><busy/></conditions><target>sip:+911140445051@ims.test</target></rule>'
        '</communication-diversion>'),
    "sip:+911140445020@ims.test": simservs(
        "csDelhi",
        '<srvcc active="true"/>'
        '<communication-waiting active="true"/>'
        '<terminating-identity-presentation-restriction active="true">'
        '<default-behaviour>presentation-restricted</default-behaviour>'
        '</terminating-identity-presentation-restriction>'
        '<outgoing-communication-barring active="true">'
        '<rule><conditions><category>international</category></conditions></rule>'
        '</outgoing-communication-barring>'
        '<explicit-communication-transfer active="true"/>'),
    # +911140445021: TIR inactive, TIP subscribed (caller can see connected identity).
    # Used as TIP control: subscribed+unrestricted -> identity passes through (no withheld).
    "sip:+911140445021@ims.test": simservs(
        "csDelhi",
        '<srvcc active="true"/>'
        '<terminating-identity-presentation active="true"/>'
        '<explicit-communication-transfer active="true"/>'),
    # +911140445030: PRBT (personalized ringback) — media-code is a tone_stream URI so no wav fixture is needed.
    "sip:+911140445030@ims.test": simservs(
        "csDelhi",
        '<personal-ringback active="true"><media-code>tone_stream://%(1000,2000,392,440)</media-code></personal-ringback>'),
    # +911140445031: network ringback / LBT.
    "sip:+911140445031@ims.test": simservs(
        "csDelhi",
        '<network-ringback active="true"/>'),
    # +911140445032: PRBT with a malicious (attacker-influenceable) media-code — a non-tone_stream
    # URI. The AS must reject it (no verbatim ringback), not turn it into an SSRF/command-exec.
    "sip:+911140445032@ims.test": simservs(
        "csDelhi",
        '<personal-ringback active="true"><media-code>http://attacker.example/pwn.wav</media-code></personal-ringback>'),
    # +911140445055/445056: CW-active subscribers used by scenario_cw_busy.
    "sip:+911140445055@ims.test": simservs(
        "csDelhi",
        '<communication-waiting active="true"/>'),
    "sip:+911140445056@ims.test": simservs(
        "csDelhi",
        '<communication-waiting active="true"/>'),
    # +911140445060: CFNRc subscriber — <not-reachable/> diverts to +911140445099 (TS 24.604).
    "sip:+911140445060@ims.test": simservs(
        "csDelhi",
        '<communication-diversion active="true">'
        '<rule id="cfnrc"><conditions><not-reachable/></conditions>'
        '<target>sip:+911140445099@ims.test</target></rule>'
        '</communication-diversion>'),
    # SP11: CAMEL subscriber — require-subscription="true" must fire for this one.
    "sip:+911140445070@ims.test": simservs(
        "csDelhi",
        '<camel-subscription-info active="true"><service-key>101</service-key>'
        '</camel-subscription-info>'),
    # SP11: plain subscriber (no camel) — require-subscription="true" must NOT fire.
    "sip:+911140445071@ims.test": simservs("csDelhi"),
    # +911140445099: SRVCC-eligible terminating subscriber used by scenario_srvcc_alerting.
    # The callee rings forever (ring_ready + sleep in dialplan) so the STN-SR arrives during alerting phase.
    "sip:+911140445099@ims.test": simservs(
        "csDelhi",
        '<srvcc active="true"/>'),
    # +911140445080: same CFU config as bob (445002), delivered wrapped in the
    # full TS 29.328 Sh-Data/RepositoryData/ServiceData envelope -- proves
    # mm_profile_parse() unwraps the envelope instead of requiring bare <simservs>.
    "sip:+911140445080@ims.test": (
        b"<Sh-Data><RepositoryData><ServiceIndication>mmtel</ServiceIndication>"
        b"<SequenceNumber>1</SequenceNumber><ServiceData>"
        b"<simservs><call-source>csDelhi</call-source>"
        b'<communication-diversion active="true">'
        b'<rule id="cfu"><conditions/><target>sip:+911140445050@ims.test</target></rule>'
        b'</communication-diversion>'
        b"</simservs></ServiceData></RepositoryData></Sh-Data>"),
    # +911140445081: CW-active profile with every envelope element -- including
    # <simservs> itself -- namespace-prefixed. Proves the search matches by local
    # name regardless of prefix. The simservs body's own children stay unprefixed,
    # matching every real HSS's TS 29.364 payload.
    "sip:+911140445081@ims.test": (
        b'<shd:Sh-Data xmlns:shd="urn:3gpp:sh">'
        b'<shd:RepositoryData><shd:ServiceData>'
        b'<shd:simservs><call-source>csDelhi</call-source>'
        b'<communication-waiting active="true"/>'
        b'</shd:simservs></shd:ServiceData></shd:RepositoryData></shd:Sh-Data>'),
    # +911140445100: HOLD subscribed — informational-only field, no enforcement.
    "sip:+911140445100@ims.test": simservs(
        "csDelhi",
        '<communication-hold active="true"/>'),
    # +911140445101: Flexible Alerting group — two targets, replaces the contacts fork.
    "sip:+911140445101@ims.test": simservs(
        "csDelhi",
        '<flexible-alerting active="true">'
        '<target>sip:+911140445102@ims.test</target>'
        '<target>sip:+911140445103@ims.test</target>'
        '</flexible-alerting>'),
    # +911140445104: MCID active — records the true caller identity via the LI/IRI audit path.
    "sip:+911140445104@ims.test": simservs(
        "csDelhi",
        '<malicious-communication-identification active="true"/>'),
    # +911140445105: CAT active — caller +911140445106 matches the rule (tone ct-vip);
    # any other caller falls back to the personal-ringback tone.
    "sip:+911140445105@ims.test": simservs(
        "csDelhi",
        '<customized-alerting-tone active="true">'
        '<rule><conditions><match>\\+911140445106</match></conditions><tone>ct-vip</tone></rule>'
        '</customized-alerting-tone>'
        '<personal-ringback active="true"><media-code>tone_stream://%(2000,4000,440,480)</media-code>'
        '</personal-ringback>'),
    # CUG: +911140445110 (caller) and +911140445111 (dest) share group 1001 -> call allowed.
    # +911140445112 is group 9999 -> call from 445110 is rejected (outgoing-access is false).
    "sip:+911140445110@ims.test": simservs(
        "csDelhi",
        '<closed-user-group active="true" outgoing-access="false">'
        '<group-id>1001</group-id></closed-user-group>'),
    "sip:+911140445111@ims.test": simservs(
        "csDelhi",
        '<closed-user-group active="true" outgoing-access="false">'
        '<group-id>1001</group-id></closed-user-group>'),
    "sip:+911140445112@ims.test": simservs(
        "csDelhi",
        '<closed-user-group active="true" outgoing-access="false">'
        '<group-id>9999</group-id></closed-user-group>'),
    # +911140445120: CCBS-active caller — busy callee should leave a pending recall record.
    "sip:+911140445120@ims.test": simservs(
        "csDelhi",
        '<completion-of-communication-on-busy-subscriber active="true"/>'),
}


def handle_sh(app, message):
    impu = ""
    try:
        impu = message.user_identity.public_identity
    except Exception:
        pass
    print(f"Sh UDR impu={impu}", flush=True)
    if MODE == "hss_silent":
        return None
    if MODE == "hss_error":
        return app.generate_answer(message, result_code=5012)
    answer = app.generate_answer(message, result_code=E_RESULT_CODE_DIAMETER_SUCCESS)
    answer.user_data = PROFILES.get(impu, simservs("csDelhi"))
    return answer


GRANT = 5 if MODE in ("short_grant", "ocs_deny_update", "aoc", "ocs_silent_update") else 60


def handle_ro(app, message):
    rtype = message.cc_request_type
    print(f"Ro CCR type={rtype} seq={message.cc_request_number} session={message.session_id}",
          flush=True)
    if MODE == "ocs_deny" and rtype == 1:
        return app.generate_answer(message, result_code=4012)
    if MODE == "ocs_5003" and rtype == 1:
        return app.generate_answer(message, result_code=5003)   # AUTHORIZATION_REJECTED: explicit deny
    if MODE == "ocs_busy" and rtype == 1:
        return app.generate_answer(message, result_code=3004)   # TOO_BUSY: OCS did not really answer
    if MODE == "ocs_deny_update" and rtype == 2:
        return app.generate_answer(message, result_code=4012)
    if MODE == "ocs_silent_initial" and rtype == 1:
        return None   # no answer: simulates OCS unreachable at CCR-I
    if MODE == "ocs_silent_update" and rtype == 2:
        return None   # no answer: simulates OCS unreachable at CCR-U
    answer = app.generate_answer(message, result_code=E_RESULT_CODE_DIAMETER_SUCCESS)
    answer.cc_request_type = rtype
    answer.cc_request_number = message.cc_request_number
    if rtype in (1, 2):
        answer.multiple_services_credit_control = [
            MultipleServicesCreditControl(
                granted_service_unit=GrantedServiceUnit(cc_time=GRANT),
                result_code=E_RESULT_CODE_DIAMETER_SUCCESS)]
    if MODE == "aoc":
        # RFC 4006 Cost-Information: unit price the AS renders as advice-of-charge.
        # value_digits=5, exponent=-2, currency 826 (GBP) -> 0.05 per unit.
        answer.cost_information = CostInformation(
            unit_value=UnitValue(value_digits=5, exponent=-2),
            currency_code=826)
    return answer


node = Node("hss.mmtel.test", "mmtel.test", ip_addresses=["127.0.0.1"],
            tcp_port=3868, vendor_ids=[VENDOR_TGPP])
fs_peer = node.add_peer("aaa://fs.mmtel.test", "mmtel.test")
sh_app = SimpleThreadingApplication(APP_3GPP_SH, is_auth_application=True,
                                    request_handler=handle_sh)
ro_app = SimpleThreadingApplication(APP_DIAMETER_CREDIT_CONTROL_APPLICATION,
                                    is_auth_application=True, request_handler=handle_ro)
node.add_application(sh_app, [fs_peer])
node.add_application(ro_app, [fs_peer])
node.start()
print(f"mmtel test peer up, mode={MODE}", flush=True)

stop = threading.Event()
signal.signal(signal.SIGTERM, lambda *a: stop.set())
signal.signal(signal.SIGINT, lambda *a: stop.set())
stop.wait()
node.stop()
