# mod_mmtel external policy hook — reference handlers

Two independent implementations of the same JSON contract the hook design
spec defines (`docs/superpowers/specs/2026-08-15-mmtel-external-policy-hook-design.md`,
§4). Each does real namespace-aware parsing of the Huawei ATS9900 SOAP
payload and demonstrates the three use cases spec §7.2 describes: OIR
(identity restriction), billing/CDR tagging, and distinctive ringing
(TS 24.182 — a feature `mod_mmtel`'s own C parser never implemented; see
`docs/HSS_UDA_MMTEL_XML.md`).

**`tests/peer/hook_peer.py` is not a starting point for either handler.** It
is a canned-response stub used by the C-side integration tests
(`tests/run_integration.sh`) — it picks one hard-coded plan from a mode
argument and does no XML parsing. The handlers here do the opposite: derive
the plan from the payload's actual content.

## Running

```bash
# Go
cd go && go build -o /tmp/mmtelhook_go . && /tmp/mmtelhook_go 8090   # POST /hook

# Python
cd python && python3 -m pip install -r requirements.txt && python3 handler.py 8091   # POST /hook
```

Point `cfg_hook.url` (see the companion C-side plan,
`docs/superpowers/plans/2026-08-15-mmtel-external-policy-hook.md`, Task 2) at
whichever one is running, e.g. `http://127.0.0.1:8090/hook`.

## Contract summary

**Request** (`POST` body, spec §4.1): `hook_point`, `hook_version` (must be
the integer `1` — reject anything else), `call_context` (session/call
metadata, an allow-listed `headers` map, a `channel_vars` map), and an
optional `user_data` object (`vendor`, `raw_xml`) — **absent entirely at
`ON_INVITE`**, since the Sh dip hasn't happened yet.

**Response** (spec §4.2): `{"actions": [...]}`. `actions` must always be a
JSON array, even when empty — `null` or an omitted field fails validation on
the C side. Each action is one flat object with a `"type"` discriminator:

| Type | Fields |
|---|---|
| `ADD_HEADER` / `MODIFY_HEADER` / `REMOVE_HEADER` | `name`, `value` |
| `SET_VARIABLE` / `EXPORT_VARIABLE` | `key`, `value` |
| `CONTINUE` / `DROP` | — |
| `REJECT` | `code` (400–699), `reason` |
| `FORWARD` | `target` |
| `REDIRECT` | `target`, optional `code` |
| `PLAY_MEDIA_THEN_CONTINUE` | `media` |

Header actions use `"name"`; variable actions use `"key"` — copied verbatim
from the spec's own examples. Full semantics (order, single-terminal-action
rule, per-hook-point legality, validate-then-execute) are in spec §4.2–4.3;
both reference handlers here only need `ADD_HEADER`, `MODIFY_HEADER`, and
`EXPORT_VARIABLE`, but a handler author extending these may need the rest.

## Namespaces (spec §7.3)

| Prefix | URI |
|---|---|
| `soapenv` | `http://schemas.xmlsoap.org/soap/envelope/` |
| `ats` | `http://www.huawei.com/ATS` |
| `xcap` | `http://uri.etsi.org/ngn/params/xml/simservs/xcap` |
| `urn` | `urn:ietf:params:xml:ns:common-policy` |
| `ext` | `http://www.huawei.com/IMS/ATS9900/extension` |

`"?"` in a field's text content is a WSDL-template placeholder, not literal
content — treat it as absent.

## Scope

The common-policy ruleset evaluator in both handlers (`common_policy.go` /
`common_policy.py`) implements exactly the two condition shapes the
distinctive-ringing use case exercises: `<urn:identity><urn:one id="..."/>`
(exact match) and `<urn:identity><urn:many/>` (wildcard). The full grammar
spec §1 describes as "16 condition types × 8 action types" is never
enumerated anywhere in this repo — extending the evaluator for a condition
type not yet seen is a one-branch addition at the single dispatch point
each implementation documents in-code.
