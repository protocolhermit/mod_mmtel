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

// Tests for the three use-case builders (OIR, billing, distinctive ringing).
package main

import "testing"

func fixtureServices(t *testing.T) *Node {
	t.Helper()
	root := loadFixture(t)
	services := root.Find(nsXCAP, "MMTelServices")
	if services == nil {
		t.Fatal("fixture missing MMTelServices")
	}
	return services
}

func TestCallerSIPURIPrefersPAIHeader(t *testing.T) {
	ctx := CallContext{
		CallerE164: "+919876543210",
		ServedIMPU: "sip:+911123456789@ims.example",
		Headers:    map[string]string{"P-Asserted-Identity": "<sip:+919876543210@ims.example>"},
	}
	if got := CallerSIPURI(ctx); got != "sip:+919876543210@ims.example" {
		t.Fatalf("got %q", got)
	}
}

func TestCallerSIPURIFallsBackToE164AndServedDomain(t *testing.T) {
	ctx := CallContext{
		CallerE164: "+919876543210",
		ServedIMPU: "sip:+911123456789@ims.example",
		Headers:    map[string]string{},
	}
	if got := CallerSIPURI(ctx); got != "sip:+919876543210@ims.example" {
		t.Fatalf("got %q", got)
	}
}

func TestCallerSIPURIDefaultDomainWhenServedIMPUHasNoAt(t *testing.T) {
	ctx := CallContext{CallerE164: "+10", ServedIMPU: "", Headers: map[string]string{}}
	if got := CallerSIPURI(ctx); got != "sip:+10@ims.example" {
		t.Fatalf("got %q", got)
	}
}

func TestBuildOIRActionsOnFixture(t *testing.T) {
	services := fixtureServices(t)
	ctx := CallContext{
		CallerE164: "+919876543210",
		ServedIMPU: "sip:+911123456789@ims.example",
		Headers:    map[string]string{"P-Asserted-Identity": "<sip:+919876543210@ims.example>"},
	}
	actions := BuildOIRActions(services, ctx)
	if len(actions) != 4 {
		t.Fatalf("got %d actions, want 4: %+v", len(actions), actions)
	}
	if actions[0].Type != "MODIFY_HEADER" || actions[0].Name != "From" {
		t.Errorf("actions[0] = %+v", actions[0])
	}
	if actions[1].Type != "ADD_HEADER" || actions[1].Name != "P-Asserted-Identity" ||
		actions[1].Value != "<sip:+919876543210@ims.example>" {
		t.Errorf("actions[1] = %+v", actions[1])
	}
	if actions[2].Type != "ADD_HEADER" || actions[2].Name != "Privacy" || actions[2].Value != "id" {
		t.Errorf("actions[2] = %+v", actions[2])
	}
	if actions[3].Type != "EXPORT_VARIABLE" || actions[3].Key != "cdr_custom_oir" || actions[3].Value != "1" {
		t.Errorf("actions[3] = %+v", actions[3])
	}
}

func TestBuildOIRActionsInactiveProducesNothing(t *testing.T) {
	const xmlDoc = `<xcap:MMTelServices xmlns:xcap="http://uri.etsi.org/ngn/params/xml/simservs/xcap">
  <xcap:complete-originating-identity-restriction>
    <xcap:originating-identity-presentation-restriction active="false">
      <xcap:default-behaviour>presentation-restricted</xcap:default-behaviour>
    </xcap:originating-identity-presentation-restriction>
  </xcap:complete-originating-identity-restriction>
</xcap:MMTelServices>`
	root, err := ParseEnvelope(xmlDoc)
	if err != nil {
		t.Fatal(err)
	}
	if got := BuildOIRActions(root, CallContext{}); got != nil {
		t.Fatalf("expected nil, got %+v", got)
	}
}

func TestBuildBillingActionsOnFixtureSkipsPlaceholder(t *testing.T) {
	services := fixtureServices(t)
	actions := BuildBillingActions(services)
	if len(actions) != 3 {
		t.Fatalf("got %d actions, want 3 (charge-source-code is a '?' placeholder): %+v",
			len(actions), actions)
	}
	want := map[string]string{
		"cdr_billing_first_level_bill_group":  "VIP",
		"cdr_billing_second_level_bill_group": "GOLD",
		"cdr_billing_call_source_code":        "CS01",
	}
	for _, a := range actions {
		if a.Type != "EXPORT_VARIABLE" {
			t.Errorf("action type = %q", a.Type)
		}
		if want[a.Key] != a.Value {
			t.Errorf("key %q = %q, want %q", a.Key, a.Value, want[a.Key])
		}
	}
}

func TestBuildRingingActionsMatchesVIPCaller(t *testing.T) {
	services := fixtureServices(t)
	ctx := CallContext{CallerE164: "+919876543210", ServedIMPU: "sip:x@ims.example", Headers: map[string]string{}}
	actions := BuildRingingActions(services, ctx)
	if len(actions) != 1 || actions[0].Name != "Alert-Info" || actions[0].Value != "<urn:alert:service:vip-tone>" {
		t.Fatalf("got %+v", actions)
	}
}

func TestBuildRingingActionsFallsBackToDefaultTone(t *testing.T) {
	services := fixtureServices(t)
	ctx := CallContext{CallerE164: "+911111111111", ServedIMPU: "sip:x@ims.example", Headers: map[string]string{}}
	actions := BuildRingingActions(services, ctx)
	if len(actions) != 1 || actions[0].Value != "<urn:alert:service:default-tone>" {
		t.Fatalf("got %+v", actions)
	}
}
