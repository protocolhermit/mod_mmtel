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

"""Builds ActionPlan actions for the three reference use cases (design spec 7.2)."""
import xcap
from common_policy import eval_ruleset
from contract import CallContext, add_header, export_variable, modify_header

BILLING_FIELDS = [
    "charge-source-code", "first-level-bill-group",
    "second-level-bill-group", "call-source-code",
]


def caller_sip_uri(ctx: CallContext) -> str:
    """Reconstructs the caller's SIP URI for matching against a common-policy
    <urn:one id="sip:..."/> condition. Prefers the caller's own
    P-Asserted-Identity header (allow-listed on call_context.headers, spec
    4.1) since that is the network-asserted identity; falls back to building
    one from caller_e164 and the served IMPU's domain when PAI was not
    forwarded (it is allow-listed, not guaranteed present)."""
    pai = ctx.headers.get("P-Asserted-Identity", "")
    if pai:
        start = pai.find("<")
        if start != -1:
            end = pai.find(">", start)
            if end != -1:
                return pai[start + 1:end]
    domain = ctx.served_impu.split("@", 1)[1] if "@" in ctx.served_impu else "ims.example"
    return f"sip:{ctx.caller_e164}@{domain}"


def build_oir_actions(services, ctx: CallContext) -> list:
    """OIR use case (spec 7.1, 7.2): the real path is
    xcap:complete-originating-identity-restriction ->
    xcap:originating-identity-presentation-restriction[@active] ->
    xcap:default-behaviour == "presentation-restricted" -- there is no
    <CustomOIR> element in the ProtocolHermit payload."""
    restrict = xcap.find(services, "xcap:complete-originating-identity-restriction")
    if restrict is None:
        return []
    oir = xcap.find(restrict, "xcap:originating-identity-presentation-restriction")
    if oir is None or xcap.attr(oir, "active") != "true":
        return []
    if xcap.text(xcap.find(oir, "xcap:default-behaviour")) != "presentation-restricted":
        return []
    return [
        modify_header("From", '"Anonymous" <sip:anonymous@anonymous.invalid>'),
        add_header("P-Asserted-Identity", f"<{caller_sip_uri(ctx)}>"),
        add_header("Privacy", "id"),
        export_variable("cdr_custom_oir", "1"),
    ]


def build_billing_actions(services) -> list:
    """Billing/CDR-tagging use case (spec 7.2): one EXPORT_VARIABLE per
    populated field under MMTel-extension/basic-part. "?" placeholder fields
    (WSDL template artefact, spec 7.3) are absent, not zero-value, and are
    skipped rather than exported as empty strings."""
    ext = xcap.find(services, "xcap:MMTel-extension")
    if ext is None:
        return []
    basic = xcap.find(ext, "xcap:basic-part")
    if basic is None:
        return []
    actions = []
    for field_name in BILLING_FIELDS:
        v = xcap.text(xcap.find(basic, f"xcap:{field_name}"))
        if not v:
            continue
        key = "cdr_billing_" + field_name.replace("-", "_")
        actions.append(export_variable(key, v))
    return actions


def build_ringing_actions(services, ctx: CallContext) -> list:
    """Distinctive-ringing use case (spec 7.2): a 3GPP TS 24.182 feature this
    project's own C parser never implemented (docs/HSS_UDA_MMTEL_XML.md),
    added here with zero C changes. Matches the caller against
    ext:complete-distinctive-ringing's common-policy ruleset and emits
    Alert-Info from the winning rule's ext:ringing-pattern."""
    complete = xcap.find(services, "ext:complete-distinctive-ringing")
    if complete is None:
        return []
    dr = xcap.find(complete, "ext:distinctive-ringing")
    if dr is None or xcap.attr(dr, "active") != "true":
        return []
    ruleset = xcap.find(dr, "urn:ruleset")
    if ruleset is None:
        return []
    winner = eval_ruleset(ruleset, caller_sip_uri(ctx))
    if winner is None:
        return []
    pattern = xcap.text(xcap.find(winner, "ext:ringing-pattern"))
    if not pattern:
        return []
    return [add_header("Alert-Info", f"<urn:alert:service:{pattern}>")]
