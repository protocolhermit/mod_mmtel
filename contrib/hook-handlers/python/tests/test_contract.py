import json

import pytest
from contract import (
    UnsupportedHookVersion,
    action_plan,
    add_header,
    export_variable,
    modify_header,
    parse_request,
)

SPEC_EXAMPLE_REQUEST = b"""{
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
      "From": "\\"Alice\\" <sip:+919876543210@ims.example>",
      "P-Asserted-Identity": "<sip:+919876543210@ims.example>",
      "Privacy": "none"
    },
    "channel_vars": {
      "mmtel_dn_set": "delhi",
      "mmtel_verstat": "TN-Validation-Passed"
    }
  },
  "user_data": {
    "vendor": "HUAWEI",
    "raw_xml": "<soapenv:Envelope ...>...</soapenv:Envelope>"
  }
}"""


def test_parse_request_matches_spec_example():
    hook_point, ctx, raw_xml = parse_request(SPEC_EXAMPLE_REQUEST)
    assert hook_point == "PRE_ROUTING"
    assert ctx.caller_e164 == "+919876543210"
    assert ctx.headers["P-Asserted-Identity"] == "<sip:+919876543210@ims.example>"
    assert ctx.channel_vars["mmtel_dn_set"] == "delhi"
    assert raw_xml == "<soapenv:Envelope ...>...</soapenv:Envelope>"


def test_parse_request_no_user_data():
    body = b'{"hook_point":"ON_INVITE","hook_version":1,"call_context":{"session_uuid":"x"}}'
    hook_point, ctx, raw_xml = parse_request(body)
    assert hook_point == "ON_INVITE"
    assert raw_xml is None


def test_parse_request_rejects_unknown_hook_version():
    body = b'{"hook_point":"PRE_ROUTING","hook_version":2,"call_context":{}}'
    with pytest.raises(UnsupportedHookVersion):
        parse_request(body)


def test_action_helpers_produce_spec_shaped_json():
    plan = action_plan([
        modify_header("From", '"Anonymous" <sip:anonymous@anonymous.invalid>'),
        add_header("P-Asserted-Identity", "<sip:+919876543210@ims.example>"),
        export_variable("cdr_custom_oir", "1"),
    ])
    decoded = json.loads(json.dumps(plan))
    actions = decoded["actions"]
    assert len(actions) == 3
    assert actions[0]["type"] == "MODIFY_HEADER" and actions[0]["name"] == "From"
    assert actions[2]["type"] == "EXPORT_VARIABLE" and actions[2]["key"] == "cdr_custom_oir"
    assert "name" not in actions[2]


def test_empty_action_plan_serializes_to_empty_array():
    assert json.dumps(action_plan([])) == '{"actions": []}'
