"""JSON wire shapes and helpers for the hook contract (design spec 4.1/4.2).

Field names are copied verbatim from the spec's JSON examples.
"""
import json
from dataclasses import dataclass, field

HOOK_VERSION = 1


@dataclass
class CallContext:
    session_uuid: str = ""
    direction: str = ""
    sip_method: str = ""
    dialog_state: str = ""
    served_impu: str = ""
    caller_e164: str = ""
    callee_e164: str = ""
    call_category: str = ""
    node_id: str = ""
    timestamp_ms: int = 0
    headers: dict = field(default_factory=dict)
    channel_vars: dict = field(default_factory=dict)

    @staticmethod
    def from_dict(d: dict) -> "CallContext":
        return CallContext(
            session_uuid=d.get("session_uuid", ""),
            direction=d.get("direction", ""),
            sip_method=d.get("sip_method", ""),
            dialog_state=d.get("dialog_state", ""),
            served_impu=d.get("served_impu", ""),
            caller_e164=d.get("caller_e164", ""),
            callee_e164=d.get("callee_e164", ""),
            call_category=d.get("call_category", ""),
            node_id=d.get("node_id", ""),
            timestamp_ms=d.get("timestamp_ms", 0),
            headers=d.get("headers") or {},
            channel_vars=d.get("channel_vars") or {},
        )


class UnsupportedHookVersion(ValueError):
    pass


def parse_request(body: bytes):
    """Returns (hook_point, CallContext, raw_xml_or_None).

    Raises UnsupportedHookVersion if hook_version != HOOK_VERSION -- handlers
    must reject an unknown version rather than guess (spec 4.1).
    """
    d = json.loads(body)
    if d.get("hook_version") != HOOK_VERSION:
        raise UnsupportedHookVersion(f"unsupported hook_version {d.get('hook_version')!r}")
    ctx = CallContext.from_dict(d.get("call_context") or {})
    user_data = d.get("user_data")
    raw_xml = user_data.get("raw_xml") if user_data else None
    return d.get("hook_point", ""), ctx, raw_xml


def add_header(name: str, value: str) -> dict:
    return {"type": "ADD_HEADER", "name": name, "value": value}


def modify_header(name: str, value: str) -> dict:
    return {"type": "MODIFY_HEADER", "name": name, "value": value}


def export_variable(key: str, value: str) -> dict:
    return {"type": "EXPORT_VARIABLE", "key": key, "value": value}


def action_plan(actions: list) -> dict:
    return {"actions": actions}
