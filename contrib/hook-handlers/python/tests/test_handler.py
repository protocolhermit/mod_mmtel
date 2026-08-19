import json

import pytest
from contract import CallContext, UnsupportedHookVersion, parse_request
from fixtures import FIXTURE_PATH
from handler import build_plan


def fixture_xml():
    with open(FIXTURE_PATH, "rb") as f:
        return f.read().decode("utf-8")


def test_build_plan_full_plan_from_fixture():
    ctx = CallContext(
        caller_e164="+919876543210",
        served_impu="sip:+911123456789@ims.example",
        headers={"P-Asserted-Identity": "<sip:+919876543210@ims.example>"},
    )
    plan = build_plan(ctx, fixture_xml())
    # 4 (OIR) + 3 (billing, charge-source-code is a placeholder) + 1 (ringing) = 8
    assert len(plan["actions"]) == 8
    last = plan["actions"][-1]
    assert last == {"type": "ADD_HEADER", "name": "Alert-Info",
                     "value": "<urn:alert:service:vip-tone>"}


def test_build_plan_no_raw_xml_returns_empty_actions():
    assert build_plan(CallContext(), None) == {"actions": []}


def test_build_plan_malformed_xml_returns_empty_plan_not_error():
    assert build_plan(CallContext(), "<not-xml") == {"actions": []}


def test_parse_request_rejects_unknown_hook_version_end_to_end():
    body = json.dumps({"hook_point": "PRE_ROUTING", "hook_version": 2,
                        "call_context": {}}).encode()
    with pytest.raises(UnsupportedHookVersion):
        parse_request(body)
