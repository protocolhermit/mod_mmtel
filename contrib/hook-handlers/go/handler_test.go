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

// HTTP handler and entrypoint tests.
package main

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"testing"
)

func fixtureXML(t *testing.T) string {
	t.Helper()
	b, err := os.ReadFile("testdata/protocolhermit_sample.xml")
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func postJSON(t *testing.T, body string) *httptest.ResponseRecorder {
	t.Helper()
	req := httptest.NewRequest(http.MethodPost, "/hook", strings.NewReader(body))
	rec := httptest.NewRecorder()
	handle(rec, req)
	return rec
}

func TestHandleFullPlanFromFixture(t *testing.T) {
	req := HookRequest{
		HookPoint:   "PRE_ROUTING",
		HookVersion: 1,
		CallContext: CallContext{
			CallerE164: "+919876543210",
			ServedIMPU: "sip:+911123456789@ims.example",
			Headers:    map[string]string{"P-Asserted-Identity": "<sip:+919876543210@ims.example>"},
		},
		UserData: &UserData{Vendor: "PROTOCOLHERMIT", RawXML: fixtureXML(t)},
	}
	b, _ := json.Marshal(req)
	rec := postJSON(t, string(b))

	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d, body = %s", rec.Code, rec.Body.String())
	}
	var plan ActionPlan
	if err := json.Unmarshal(rec.Body.Bytes(), &plan); err != nil {
		t.Fatal(err)
	}
	// 4 (OIR) + 3 (billing, charge-source-code is a placeholder) + 1 (ringing) = 8
	if len(plan.Actions) != 8 {
		t.Fatalf("got %d actions, want 8: %+v", len(plan.Actions), plan.Actions)
	}
	last := plan.Actions[len(plan.Actions)-1]
	if last.Name != "Alert-Info" || last.Value != "<urn:alert:service:vip-tone>" {
		t.Errorf("last action = %+v", last)
	}
}

func TestHandleRejectsUnknownHookVersion(t *testing.T) {
	rec := postJSON(t, `{"hook_point":"PRE_ROUTING","hook_version":2,"call_context":{}}`)
	if rec.Code != http.StatusBadRequest {
		t.Fatalf("status = %d, want 400", rec.Code)
	}
}

func TestHandleNoUserDataReturnsEmptyArrayNotNull(t *testing.T) {
	rec := postJSON(t, `{"hook_point":"ON_INVITE","hook_version":1,"call_context":{}}`)
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d", rec.Code)
	}
	if got := strings.TrimSpace(rec.Body.String()); got != `{"actions":[]}` {
		t.Fatalf("body = %s, want {\"actions\":[]}", got)
	}
}

func TestHandleMalformedXMLReturnsEmptyPlanNotError(t *testing.T) {
	body := `{"hook_point":"PRE_ROUTING","hook_version":1,"call_context":{},` +
		`"user_data":{"vendor":"PROTOCOLHERMIT","raw_xml":"<not-xml"}}`
	rec := postJSON(t, body)
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d, body = %s", rec.Code, rec.Body.String())
	}
	if got := strings.TrimSpace(rec.Body.String()); got != `{"actions":[]}` {
		t.Fatalf("body = %s", got)
	}
}

func TestHandleRejectsGET(t *testing.T) {
	req := httptest.NewRequest(http.MethodGet, "/hook", nil)
	rec := httptest.NewRecorder()
	handle(rec, req)
	if rec.Code != http.StatusMethodNotAllowed {
		t.Fatalf("status = %d, want 405", rec.Code)
	}
}
