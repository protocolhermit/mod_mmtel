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

// Tests for common_policy.go's ruleset evaluation.
package main

import "testing"

func ringset(t *testing.T) *Node {
	t.Helper()
	root := loadFixture(t)
	services := root.Find(nsXCAP, "MMTelServices")
	complete := services.Find(nsExt, "complete-distinctive-ringing")
	dr := complete.Find(nsExt, "distinctive-ringing")
	return dr.Find(nsURN, "ruleset")
}

func TestEvalRulesetMatchesExactIdentity(t *testing.T) {
	ruleset := ringset(t)
	actions := EvalRuleset(ruleset, "sip:+919876543210@ims.example")
	if actions == nil {
		t.Fatal("expected a match")
	}
	if got := Text(actions.Find(nsExt, "ringing-pattern")); got != "vip-tone" {
		t.Fatalf("ringing-pattern = %q, want vip-tone", got)
	}
}

func TestEvalRulesetFallsThroughToWildcard(t *testing.T) {
	ruleset := ringset(t)
	actions := EvalRuleset(ruleset, "sip:+911111111111@ims.example")
	if actions == nil {
		t.Fatal("expected the <urn:many/> rule to match")
	}
	if got := Text(actions.Find(nsExt, "ringing-pattern")); got != "default-tone" {
		t.Fatalf("ringing-pattern = %q, want default-tone", got)
	}
}

func TestEvalRulesetNoMatch(t *testing.T) {
	const xmlDoc = `<urn:ruleset xmlns:urn="urn:ietf:params:xml:ns:common-policy">
  <urn:rule id="only-one">
    <urn:conditions><urn:identity><urn:one id="sip:+10@x"/></urn:identity></urn:conditions>
    <urn:actions/>
  </urn:rule>
</urn:ruleset>`
	root, err := ParseEnvelope(xmlDoc)
	if err != nil {
		t.Fatal(err)
	}
	if got := EvalRuleset(root, "sip:+920@x"); got != nil {
		t.Fatalf("expected no match, got %+v", got)
	}
}

func TestConditionsMatchEmptyConditionsIsUnconditional(t *testing.T) {
	const xmlDoc = `<urn:ruleset xmlns:urn="urn:ietf:params:xml:ns:common-policy">
  <urn:rule id="always">
    <urn:conditions/>
    <urn:actions><tag>hit</tag></urn:actions>
  </urn:rule>
</urn:ruleset>`
	root, err := ParseEnvelope(xmlDoc)
	if err != nil {
		t.Fatal(err)
	}
	actions := EvalRuleset(root, "sip:+anything@x")
	if actions == nil {
		t.Fatal("expected empty <urn:conditions/> to match unconditionally")
	}
}

func TestEvalRulesetNilRuleset(t *testing.T) {
	if got := EvalRuleset(nil, "sip:+1@x"); got != nil {
		t.Fatalf("expected nil, got %+v", got)
	}
}
