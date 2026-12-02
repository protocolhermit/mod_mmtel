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

// JSON contract types tests (contract.go).
package main

import (
	"encoding/json"
	"testing"
)

const specExampleRequest = `{
  "hook_point": "PRE_ROUTING",
  "hook_version": 1,
  "call_context": {
    "session_uuid": "6f2c1e...",
    "direction": "term",
    "sip_method": "INVITE",
    "dialog_state": "early",
    "served_impu": "sip:+919876543210@ims.example",
    "caller_e164": "+919876543210",
    "callee_e164": "+911123456789",
    "call_category": "national",
    "node_id": "fs-01",
    "timestamp_ms": 1755244800123,
    "headers": {
      "From": "\"Alice\" <sip:+919876543210@ims.example>",
      "P-Asserted-Identity": "<sip:+919876543210@ims.example>",
      "Privacy": "none"
    },
    "channel_vars": {
      "mmtel_dn_set": "delhi",
      "mmtel_verstat": "TN-Validation-Passed"
    }
  },
  "user_data": {
    "vendor": "PROTOCOLHERMIT",
    "raw_xml": "<soapenv:Envelope ...>...</soapenv:Envelope>"
  }
}`

func TestHookRequestUnmarshalMatchesSpecExample(t *testing.T) {
	var req HookRequest
	if err := json.Unmarshal([]byte(specExampleRequest), &req); err != nil {
		t.Fatal(err)
	}
	if req.HookPoint != "PRE_ROUTING" {
		t.Errorf("hook_point = %q", req.HookPoint)
	}
	if req.HookVersion != 1 {
		t.Errorf("hook_version = %d", req.HookVersion)
	}
	if req.CallContext.CallerE164 != "+919876543210" {
		t.Errorf("caller_e164 = %q", req.CallContext.CallerE164)
	}
	if req.CallContext.Headers["P-Asserted-Identity"] != "<sip:+919876543210@ims.example>" {
		t.Errorf("headers[P-Asserted-Identity] = %q", req.CallContext.Headers["P-Asserted-Identity"])
	}
	if req.CallContext.ChannelVars["mmtel_dn_set"] != "delhi" {
		t.Errorf("channel_vars[mmtel_dn_set] = %q", req.CallContext.ChannelVars["mmtel_dn_set"])
	}
	if req.UserData == nil || req.UserData.Vendor != "PROTOCOLHERMIT" {
		t.Errorf("user_data.vendor = %+v", req.UserData)
	}
}

func TestHookRequestUserDataOmittedWhenAbsent(t *testing.T) {
	const noUserData = `{"hook_point":"ON_INVITE","hook_version":1,
	  "call_context":{"session_uuid":"x","headers":{},"channel_vars":{}}}`
	var req HookRequest
	if err := json.Unmarshal([]byte(noUserData), &req); err != nil {
		t.Fatal(err)
	}
	if req.UserData != nil {
		t.Fatalf("expected nil UserData, got %+v", req.UserData)
	}
}

func TestActionHelpersProduceSpecShapedJSON(t *testing.T) {
	plan := ActionPlan{Actions: []Action{
		ModifyHeader("From", `"Anonymous" <sip:anonymous@anonymous.invalid>`),
		AddHeader("P-Asserted-Identity", "<sip:+919876543210@ims.example>"),
		ExportVariable("cdr_custom_oir", "1"),
	}}
	b, err := json.Marshal(plan)
	if err != nil {
		t.Fatal(err)
	}

	var decoded map[string]interface{}
	if err := json.Unmarshal(b, &decoded); err != nil {
		t.Fatal(err)
	}
	actions := decoded["actions"].([]interface{})
	if len(actions) != 3 {
		t.Fatalf("got %d actions, want 3", len(actions))
	}
	a0 := actions[0].(map[string]interface{})
	if a0["type"] != "MODIFY_HEADER" || a0["name"] != "From" {
		t.Errorf("actions[0] = %+v", a0)
	}
	a2 := actions[2].(map[string]interface{})
	if a2["type"] != "EXPORT_VARIABLE" || a2["key"] != "cdr_custom_oir" {
		t.Errorf("actions[2] = %+v", a2)
	}
	if _, present := a2["name"]; present {
		t.Errorf("EXPORT_VARIABLE must use key, not name: %+v", a2)
	}
}

func TestEmptyActionPlanMarshalsToEmptyArrayNotNull(t *testing.T) {
	plan := ActionPlan{Actions: []Action{}}
	b, err := json.Marshal(plan)
	if err != nil {
		t.Fatal(err)
	}
	if string(b) != `{"actions":[]}` {
		t.Fatalf("got %s, want {\"actions\":[]} -- a null actions field fails "+
			"mm_hook_json_parse_plan's cJSON_Array check on the C side", b)
	}
}
