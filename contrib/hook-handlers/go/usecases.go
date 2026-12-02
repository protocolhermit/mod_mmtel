// SPDX-License-Identifier: GPL-3.0-or-later
//
// mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
// Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// Builds ActionPlan actions for the three reference use cases: OIR
// (originating-identity-presentation-restriction), billing/CDR-tagging, and
// distinctive ringing. Each function implements spec 7.2's use case description
// by walking the MMTelServices XML and accumulating the actions to return.
package main

import "strings"

// CallerSIPURI reconstructs the caller's SIP URI for matching against a
// common-policy <urn:one id="sip:..."/> condition. Prefers the caller's own
// P-Asserted-Identity header (already on the allow-listed call_context.headers,
// spec 4.1) since that is the network-asserted identity; falls back to
// building one from caller_e164 and the served IMPU's domain when PAI was not
// forwarded (it is allow-listed, not guaranteed present).
func CallerSIPURI(ctx CallContext) string {
	if pai := ctx.Headers["P-Asserted-Identity"]; pai != "" {
		if start := strings.Index(pai, "<"); start != -1 {
			if end := strings.Index(pai[start:], ">"); end != -1 {
				return pai[start+1 : start+end]
			}
		}
	}
	domain := "ims.example"
	if at := strings.Index(ctx.ServedIMPU, "@"); at != -1 {
		domain = ctx.ServedIMPU[at+1:]
	}
	return "sip:" + ctx.CallerE164 + "@" + domain
}

// BuildOIRActions implements the OIR use case (spec 7.1, 7.2): the real path
// is xcap:complete-originating-identity-restriction ->
// xcap:originating-identity-presentation-restriction[@active] ->
// xcap:default-behaviour == "presentation-restricted" -- there is no
// <CustomOIR> element in the ProtocolHermit payload.
func BuildOIRActions(services *Node, ctx CallContext) []Action {
	restrict := services.Find(nsXCAP, "complete-originating-identity-restriction")
	if restrict == nil {
		return nil
	}
	oir := restrict.Find(nsXCAP, "originating-identity-presentation-restriction")
	if oir == nil || oir.Attr("active") != "true" {
		return nil
	}
	if Text(oir.Find(nsXCAP, "default-behaviour")) != "presentation-restricted" {
		return nil
	}
	return []Action{
		ModifyHeader("From", `"Anonymous" <sip:anonymous@anonymous.invalid>`),
		AddHeader("P-Asserted-Identity", "<"+CallerSIPURI(ctx)+">"),
		AddHeader("Privacy", "id"),
		ExportVariable("cdr_custom_oir", "1"),
	}
}

var billingFields = []string{
	"charge-source-code", "first-level-bill-group",
	"second-level-bill-group", "call-source-code",
}

// BuildBillingActions implements the billing/CDR-tagging use case (spec 7.2):
// one EXPORT_VARIABLE per populated field under MMTel-extension/basic-part.
// "?" placeholder fields (WSDL template artefact, spec 7.3) are absent, not
// zero-value, and are skipped rather than exported as empty strings.
func BuildBillingActions(services *Node) []Action {
	ext := services.Find(nsXCAP, "MMTel-extension")
	if ext == nil {
		return nil
	}
	basic := ext.Find(nsXCAP, "basic-part")
	if basic == nil {
		return nil
	}
	var actions []Action
	for _, field := range billingFields {
		v := Text(basic.Find(nsXCAP, field))
		if v == "" {
			continue
		}
		key := "cdr_billing_" + strings.ReplaceAll(field, "-", "_")
		actions = append(actions, ExportVariable(key, v))
	}
	return actions
}

// BuildRingingActions implements the distinctive-ringing use case (spec 7.2):
// a 3GPP TS 24.182 feature this project's own C parser never implemented
// (docs/HSS_UDA_MMTEL_XML.md), added here with zero C changes. Matches the
// caller against ext:complete-distinctive-ringing's common-policy ruleset and
// emits Alert-Info from the winning rule's ext:ringing-pattern.
func BuildRingingActions(services *Node, ctx CallContext) []Action {
	complete := services.Find(nsExt, "complete-distinctive-ringing")
	if complete == nil {
		return nil
	}
	dr := complete.Find(nsExt, "distinctive-ringing")
	if dr == nil || dr.Attr("active") != "true" {
		return nil
	}
	ruleset := dr.Find(nsURN, "ruleset")
	if ruleset == nil {
		return nil
	}
	winner := EvalRuleset(ruleset, CallerSIPURI(ctx))
	if winner == nil {
		return nil
	}
	pattern := Text(winner.Find(nsExt, "ringing-pattern"))
	if pattern == "" {
		return nil
	}
	return []Action{AddHeader("Alert-Info", "<urn:alert:service:"+pattern+">")}
}
