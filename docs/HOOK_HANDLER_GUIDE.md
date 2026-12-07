# External Policy Hook — Handler & Operator Guide

This guide answers four questions about `mod_mmtel`'s external policy hook:
what XML content the module already handles on its own, exactly what gets
sent to an external handler and how, what a handler must send back and how
`mod_mmtel` acts on it, and whether — and how — a hook can override or
bypass the module's own built-in behavior.

It combines reference material (exact field names, tables, JSON shapes) with
practical how-to guidance for someone writing a handler, and configuration
guidance for someone turning the feature on. Sections are marked **[Handler
author]** or **[Operator]** where the audience matters; most of §§1–7 is
useful to both.

Companion documents (do not duplicate — cross-reference):
- [`HSS_UDA_MMTEL_XML.md`](HSS_UDA_MMTEL_XML.md) — exhaustive reference for every `<simservs>` XML element `mod_mmtel` parses natively.
- [`FEATURES.md` §3.24](FEATURES.md#324-external-policy-hooks) — the feature catalogue entry (implementation files, action catalogue, security boundaries).
- [`CONFIGURATION.md` §2.15](CONFIGURATION.md#215-hook--external-policy-hook) — the full `cfg_hook` parameter reference.
- [`../proto/mmtel_hook.proto`](../proto/mmtel_hook.proto) — the normative schema (not compiled into this build; JSON is the v1 wire format).
- [`../contrib/hook-handlers/README.md`](../contrib/hook-handlers/README.md) — quick contract reference alongside the Go/Python reference implementations.

## Table of contents

1. [Overview](#1-overview)
2. [What mod_mmtel already handles by default](#2-what-mod_mmtel-already-handles-by-default)
3. [The five hook points](#3-the-five-hook-points)
4. [What gets sent to the hook — the request contract](#4-what-gets-sent-to-the-hook--the-request-contract)
5. [How to process the data](#5-how-to-process-the-data)
6. [What to return — the response contract](#6-what-to-return--the-response-contract)
7. [Bypassing default mod_mmtel behavior via hooks](#7-bypassing-default-mod_mmtel-behavior-via-hooks)
8. [Configuration & operations](#8-configuration--operations)
9. [Reference implementations](#9-reference-implementations)
10. [Quick-reference checklists](#10-quick-reference-checklists)

---

## 1. Overview

The ProtocolHermit HAS9900 HSS, in this deployment, answers a Diameter Sh User-Data
request with far more than `mod_mmtel`'s C parser (`mm_profile.c`) knows how
to read: a SOAP envelope carrying an XCAP `MMTelServices` tree, a
`urn:ietf:params:xml:ns:common-policy` ruleset grammar, a CAMEL block, a
`MMTel-extension` billing block, an `OdbForImsOrientedServices` barring
block, and a `http://www.protocolhermit.com/IMS/HAS9900/extension` vendor namespace.
`mm_profile_parse()` only understands a small, flat `<simservs>` document
(§2) — anything outside that shape is invisible to it.

Extending the C parser to cover the fuller payload was rejected by design:
the schema is vendor-controlled, will change without this project's
involvement, and the ruleset grammar behind it is genuinely complex (16
condition types × 8 action types, recursive, per the design spec's problem
statement — though as §5.5 explains, nothing in this repo enumerates all 16,
and the reference handlers implement only the two shapes they actually
need). Instead, `mod_mmtel` forwards the raw XML plus call context to an
external HTTP handler and executes the structured plan the handler returns.

**Two execution paths run for every call, independently:**

1. **The internal engine** (`mm_profile.c` + `mm_services.c`) always parses
   whatever `<simservs>` content it can find and always applies its own
   supplementary-service logic (CDIV, barring, OIR, CW, and the rest of
   §2). This never stops running, hook or no hook.
2. **The external hook** is opt-in, per hook point, per `cfg_hook` row. With
   no rows enabled, it is completely inert and the module behaves exactly
   as it would with no hook feature at all.

The hook **augments** the pipeline; it does not **displace** `mm_services.c`
— that is an explicit non-goal in the design spec. But because a hook's
terminal action can end the call before later pipeline steps run, and
because some hook actions are specifically documented to override outputs
the internal engine also produces (e.g. `FORWARD` overriding the CDIV
target), a hook *can* effectively override or bypass specific built-in
decisions on a per-call basis. §7 works through exactly what that does and
doesn't cover.

---

## 2. What mod_mmtel already handles by default

### 2.1 Envelope handling

3GPP TS 29.328/29.329 define the Sh `User-Data` AVP as XML rooted at
`<Sh-Data>`, wrapping the real payload inside
`<RepositoryData><ServiceData>`. `mod_mmtel` does not require that
envelope: `mm_profile_parse()` performs a **namespace-tolerant, depth-first
search for a node named `simservs` anywhere** under the parsed `User-Data`
root, before reading any service element. A literal TS 29.328 envelope, a
bare `<simservs>` document, and a namespace-prefixed variant
(`<shd:Sh-Data>...<shd:simservs>`) all resolve identically — no HSS-side
patching and no module configuration is required.

**If no `simservs` element exists anywhere in the document**, parsing falls
back to treating the raw root as the body: every service lookup misses, the
module proceeds with an empty profile (`found = 1`, no services active),
and — critically — **the call is not failed**. This is also exactly the
shape of the fuller ProtocolHermit HAS9900 payload (§2.4), which has no
`<simservs>` element at all. See §2.5.

### 2.2 Standard 3GPP `<simservs>` elements

Every one of the ~17 standard MMTel supplementary services this project
tracks has some implementation in `mm_profile.c`/`mm_services.c` today.
Most are boolean or simplified subsets of the full TS 24.6xx schema — this
is the single biggest reason a vendor's own richer representation of the
same service (e.g. ProtocolHermit's `ext:complete-distinctive-ringing`, §2.4) still
needs a hook to reach: the C parser's version of a service and the vendor's
own extension for the "same" service are frequently two different XML
structures entirely.

| Element | Service | 3GPP spec | Status |
|---|---|---|---|
| *(none — implicit)* | OIP (originating-identity-presentation) | TS 24.607 | Implemented — no element needed; PAI passes through untouched when OIR is off. |
| `<originating-identity-presentation-restriction active>` | OIR | TS 24.607 | Partially implemented — `active` boolean read; `<default-behaviour>` child accepted but ignored *by the C parser* (the hook can honour it — see §2.4/§7.1's OIR example). |
| `<communication-diversion active>` + `<rule>` | CDIV (CFU/CFB/CFNR/CFNRc) | TS 24.604 | Implemented, simplified schema — flat `<rule><conditions/><target/>` instead of the common-policy `<ruleset><rule><conditions/><actions><forward-to>` structure. `<not-registered/>` condition, `<media>`, `<rule-deactivated/>`, and forwarded-to-uri-restriction are not recognized. |
| `<incoming-communication-barring active>` + rules | ICB | TS 24.611 | Implemented — rule conditions: `<anonymous/>`, `<match>` (PCRE), `<category>`. |
| `<outgoing-communication-barring active>` + rules | OCB | TS 24.611 | Implemented — same rule grammar as ICB. |
| `<anonymous-communication-rejection>` | ACR | TS 24.611 | Partially implemented, non-conformant placement — modelled as an `<anonymous/>` *condition inside an ICB rule*, not the dedicated top-level element the spec defines. |
| `<communication-waiting active>` | CW | TS 24.615 | Implemented — boolean only. |
| `<communication-hold active>` | HOLD | TS 24.610 | Implemented, informational only — parsed and logged; no enforcement, since native SIP hold already works unconditionally via the module's own bypass_media architecture. |
| `<advice-of-charge active>` + `<type>` | AoC | TS 24.647 | Implemented, simplified — `type` ∈ `aoc-s`\|`aoc-d`\|`aoc-e`\|`all`. |
| `<terminating-identity-presentation-restriction active>` | TIR | TS 24.608 | Partially implemented — boolean only, same `<default-behaviour>` gap as OIR. |
| `<terminating-identity-presentation active>` | TIP | TS 24.608 | Implemented — boolean subscription flag. |
| `<explicit-communication-transfer active>` | ECT | TS 24.629 | Partially implemented — single permission flag; no blind/attended distinction. |
| `<flexible-alerting active>` + `<target>` | FA | TS 24.604 Annex | Implemented — group target list replaces the served user's own registered contacts in multi-device forking. |
| `<malicious-communication-identification active>` | MCID | TS 24.616 | Implemented, passive logging only — drives always-on caller-identity audit logging, no live invocation mechanism. |
| `<customized-alerting-tone active>` + `<rule>` | CAT | TS 24.182 | Implemented — **reuses the barring rule/match grammar** (same `<anonymous/>`/`<match>`/`<category>` conditions as CDIV/ICB/OCB). A matching rule's `<tone>` takes precedence over the vendor `<personal-ringback>` field (§2.3); no match falls through unchanged. **This is not the same feature as the ProtocolHermit extension's own distinctive-ringing block — see the callout in §2.4.** |
| `<completion-of-communication-on-busy-subscriber>`/`-on-no-reply active` | CCBS/CCNR | TS 24.6xx | Implemented, single-shot — one recall attempt per event, no re-arming. |
| `<closed-user-group active outgoing-access>` + `<group-id>` | CUG | TS 24.654 | Implemented — one extra Sh lookup checks the resolved destination's group-id. |

Two more standard services exist but are **not sourced from this XML at
all**, so they're not in the table above: MWI is pushed via the `mmtel mwi`
API from an external voicemail platform, and CONF is driven purely by
`mmtel.conf`'s `factory-uri-match`, with no per-subscriber HSS flag read.

### 2.3 Vendor-addition elements

Six elements have no 3GPP `<simservs>` counterpart at all but are read by
`mm_profile.c` today, as unnamespaced siblings of the standard elements:

| Element | Purpose |
|---|---|
| `<call-source>` | Routing input for number analysis — not a supplementary service. |
| `<roaming-allowed active>` | Inverse logic: presence + `active="false"` forces home-routing; absent means allowed. |
| `<srvcc active>` | Drives the B2BUA anchor gate. |
| `<personal-ringback active>` + `<media-code>` | Vendor PRBT; falls back into effect only when no CAT rule (§2.2) matches. |
| `<network-ringback active>` | AS-generated ringback / LBT. |
| `<camel-subscription-info active>` + `<service-key>` | Delivery vehicle to the IM-SSF sidecar — the real CAMEL/IN Subscription Info is CS-domain HSS→S-CSCF data on a different transport plane; this is a flat convenience copy, `service-key` only. |

### 2.4 What is NOT handled — reaches `raw_xml` completely untouched

The ProtocolHermit HAS9900's actual real-world payload is not the flat `<simservs>`
document §2.2/§2.3 describe. It is the fuller SOAP-wrapped structure §1
describes, and essentially none of it overlaps with what `mm_profile.c`
reads. This is the whole reason the hook exists:

- **The XCAP `MMTelServices` tree** — the proper TS 24.623/XCAP
  representation of services, structurally unrelated to the flat
  `<simservs>` shape the C parser expects, even where a service exists in
  both forms (OIR is the clearest example: see §7.1's worked case).
- **`urn:ietf:params:xml:ns:common-policy` rulesets** — the real
  condition/action grammar (RFC 4745) that CDIV, barring, and the vendor's
  own distinctive-ringing extension are built on in the actual payload,
  as opposed to the simplified rule grammar `mm_profile.c` implements.
- **The `MMTel-extension` billing block** (`basic-part` →
  `charge-source-code`, `first-level-bill-group`, `second-level-bill-group`,
  `call-source-code`) — CDR/billing metadata with no `mm_profile.c`
  counterpart at all.
- **`ext:complete-distinctive-ringing`** (the ProtocolHermit extension namespace's
  own distinctive-ringing block, matched via a common-policy ruleset
  against the caller's identity) — **a genuinely different feature from the
  `<customized-alerting-tone>` element §2.2 already implements.** CAT uses
  the module's own simplified rule grammar on a standard `<simservs>`
  element; this is the vendor's own, separately-schemad extension, in the
  real common-policy grammar, that the C parser has never looked at. See
  §5.4/§7.1 for the reference handler that processes it.
- **`OdbForImsOrientedServices`** — an Operator-Determined-Barring block in
  the ProtocolHermit extension namespace, named in the design spec's problem
  statement. No `mm_profile.c` equivalent exists; a handler that needs it
  parses it directly out of `raw_xml`.
- **The CAMEL `im-csi-information` block** inside the XCAP tree — richer
  than, and structurally distinct from, the flat `<camel-subscription-info>`
  vendor addition §2.3 already reads.
- **Anything else the document contains that has no recognizable
  `simservs` element anywhere** — falls back to the empty-profile case
  (§2.1) for the internal engine, but still reaches the hook intact.

### 2.5 The no-`simservs` fallback is not a dead end

Before this feature existed, a document with no `simservs` element anywhere
was silently discarded — every internal service lookup missed, and nothing
downstream ever saw the raw bytes. That parser behavior is **unchanged and
still correct** for the internal engine's own purposes. What changed is
that `mm_profile.c` is no longer the only consumer of that AVP: at every
hook point except `ON_INVITE` (§3), the same `diameter_avp_User-Data`
channel variable `mm_profile.c` reads is forwarded **verbatim** as
`user_data.raw_xml` to whichever handler is configured, regardless of
whether the C parser found anything recognizable in it.

---

## 3. The five hook points

Three points are synchronous and can gate the call; two are event-bound
notifications and cannot. Confusing these two categories is the most
common way to misuse this feature.

| Point | Position in the pipeline | Character | `user_data` present? |
|---|---|---|---|
| `ON_INVITE` | After served-IMPU derivation and the LI check, before the Sh fetch | Synchronous, in-pipeline | **No** — the Sh dip hasn't happened yet |
| `PRE_ROUTING` | After number analysis / ENUM / roaming / STIR verstat / spam, before the barring verdict | Synchronous, in-pipeline — **the primary integration point** | Yes |
| `PRE_ANSWER` | Immediately before `mm_services_route()` bridges | Synchronous, in-pipeline — the last hand-off moment | Yes |
| `ON_RESPONSE` | New `CHANNEL_PROGRESS` binding (18x) + the existing `CHANNEL_HANGUP_COMPLETE` binding (final non-2xx) | **Async, event-bound** | Yes |
| `POST_DIAL` | Alongside the existing `CHANNEL_HANGUP_COMPLETE` handlers, after teardown | **Async, event-bound**, fire-and-forget | Yes |

**`PRE_ANSWER` is not a pre-200-OK gate.** FreeSWITCH event handlers are
notifications, not interceptors — once the far leg is bridged, `mod_mmtel`
cannot hold its own SIP response. `PRE_ANSWER` is the *last synchronous
moment before hand-off*, not a way to intercept the callee's answer. The
name is kept for contract familiarity; this is the correction to read
before assuming otherwise.

In practice, `POST_DIAL`'s async job frequently finds the channel already
torn down by the time a worker thread processes it — a normal race, not an
error — and no-ops without ever contacting the handler. A handler relying
on `POST_DIAL` for reliable post-call notification should expect most
invocations not to actually fire.

---

## 4. What gets sent to the hook — the request contract

### 4.1 Transport

**[Operator]** HTTP POST, JSON body, to `cfg_hook.url` for that point. A
pool of pre-warmed, keepalive libcurl connections backs every request
(§8.1) — the 5–10ms latency figure sometimes quoted for this feature only
holds on that warm path; `timeout_ms` (default 50ms) is a safety ceiling,
not the target.

**[Handler author]** Your endpoint receives a `POST` with
`Content-Type: application/json` (mirror it back on your response) and must
respond within `timeout_ms`. There is no required response `Content-Type`
enforcement on the module side, but returning valid, well-formed JSON is
the only thing that gets your plan executed — anything else engages the
fail policy (§6.5, §8.4) exactly as if you had not responded.

### 4.2 Top-level fields

```json
{
  "hook_point": "PRE_ROUTING",
  "hook_version": 1,
  "call_context": { "...": "see §4.3" },
  "user_data": { "...": "see §4.5, omitted at ON_INVITE" }
}
```

| Field | Type | Notes |
|---|---|---|
| `hook_point` | string | One of `ON_INVITE`, `PRE_ROUTING`, `PRE_ANSWER`, `ON_RESPONSE`, `POST_DIAL` (§3). |
| `hook_version` | integer | Always `1` in this version of the contract. **Reject any other value rather than guess** — a version bump means the wire shape changed. |

### 4.3 `call_context`

| Field | Type | Notes |
|---|---|---|
| `session_uuid` | string | FreeSWITCH channel UUID. |
| `direction` | string | `"orig"` \| `"term"`. |
| `sip_method` | string | Almost always `"INVITE"`. |
| `dialog_state` | string | `"early"` \| `"confirmed"`. |
| `served_impu` | string | `sip:` URI of the served subscriber. |
| `caller_e164` | string | E.164, no `sip:`/`tel:` prefix. |
| `callee_e164` | string | E.164. |
| `call_category` | string | e.g. `"national"`, `"international"` — output of number analysis. |
| `node_id` | string | Identifies the FreeSWITCH instance handling the call. |
| `timestamp_ms` | integer | Unix epoch milliseconds. |
| `headers` | object (string→string) | **Allow-listed only** — see §4.4, never every header on the channel. |
| `channel_vars` | object (string→string) | A small fixed set of `mmtel_*` variables (e.g. `mmtel_dn_set`, `mmtel_verstat`), not the whole channel-variable namespace. |
| `response_code` | integer | **`ON_RESPONSE` only.** The SIP response code that triggered the hook. |
| `response_reason` | string | **`ON_RESPONSE` only.** |

### 4.4 The header allow-list

**[Operator]** `cfg_hook.header_allowlist` (default
`From,To,P-Asserted-Identity,Privacy`) bounds exactly which SIP headers
appear in `call_context.headers`. This is a deliberate PII/payload-size
control, not an oversight — raise it only for headers a handler genuinely
needs.

**[Handler author]** Never assume a header is present just because it's
"usually" set. Handle a missing key in `headers` the same way you'd handle
an absent optional field — it means the operator didn't allow-list it, not
that the call has no such header.

### 4.5 `user_data`

```json
"user_data": {
  "vendor": "PROTOCOLHERMIT",
  "raw_xml": "<soapenv:Envelope ...>...</soapenv:Envelope>"
}
```

| Field | Notes |
|---|---|
| `vendor` | **Configuration-supplied, never sniffed from the document.** `cfg_hook.vendor` (default `STANDARD_3GPP`). `PROTOCOLHERMIT` and `STANDARD_3GPP` are conventions this codebase happens to use, not an enum the C side validates — a handler serving multiple vendors typically dispatches on this field first. |
| `raw_xml` | The `diameter_avp_User-Data` channel variable, **verbatim** — the exact same bytes `mm_profile.c` itself reads (§2.1), unparsed, un-normalized, whatever the HSS actually sent. |

**`user_data` is entirely absent — not present with empty fields, the key
itself is missing — at `ON_INVITE`.** The Sh dip hasn't happened yet at
that point, so there is nothing to forward. A handler must treat a missing
`user_data` (or an empty `raw_xml`) as "nothing to do here," not as an
error condition.

### 4.6 Full example

```json
{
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
}
```

### 4.7 How the reference handlers parse this

Go (`contrib/hook-handlers/go/contract.go`) decodes straight into a struct
with matching JSON tags:

```go
type HookRequest struct {
	HookPoint   string      `json:"hook_point"`
	HookVersion int         `json:"hook_version"`
	CallContext CallContext `json:"call_context"`
	UserData    *UserData   `json:"user_data,omitempty"`
}
```

`UserData` is a pointer specifically so a decoded `HookRequest` can
distinguish "field absent" (`nil`) from "field present but empty" — exactly
the `ON_INVITE` case §4.5 describes.

Python (`contrib/hook-handlers/python/contract.py`) parses by hand for the
same reason — a plain `dict.get()` naturally returns `None` for a missing
key without needing a nullable wrapper type:

```python
def parse_request(body: bytes):
    d = json.loads(body)
    if d.get("hook_version") != HOOK_VERSION:
        raise UnsupportedHookVersion(f"unsupported hook_version {d.get('hook_version')!r}")
    ctx = CallContext.from_dict(d.get("call_context") or {})
    user_data = d.get("user_data")
    raw_xml = user_data.get("raw_xml") if user_data else None
    return d.get("hook_point", ""), ctx, raw_xml
```

Both reject an unrecognized `hook_version` immediately, before touching
`call_context` or `raw_xml` — see §5.1.

---

## 5. How to process the data

**[Handler author]** This section walks through the steps a handler should
take, in order, using the two reference implementations
(`contrib/hook-handlers/{go,python}/`, §9) as worked examples. Both are
fully tested against a real ProtocolHermit-shaped fixture and are meant to be
copied from, not just read.

### 5.1 Validate `hook_version` first

Before looking at anything else, confirm `hook_version == 1` and reject the
request (HTTP 400 is what both reference handlers use) if it isn't. Do not
attempt to guess at a newer or older shape — a version bump means fields
were added, removed, or renamed, and guessing wrong risks silently
misinterpreting the request.

```go
if req.HookVersion != HookVersion {
    http.Error(w, fmt.Sprintf("unsupported hook_version %d", req.HookVersion),
        http.StatusBadRequest)
    return
}
```

### 5.2 Search generically — don't bind to a fixed structure

The single most important design decision in both reference handlers: the
XML tree is searched by **`(namespace, local-name)`**, not parsed into
fixed structs/classes that mirror one snapshot of the schema. This mirrors
`mm_profile_parse()`'s own tolerant depth-first search for `simservs`
(§2.1) — the vendor schema is out of this project's control and will
change, so any code that assumes a specific ancestor chain is fragile by
construction.

Go's `xcap.go` defines a generic `Node` and searches it recursively:

```go
func (n *Node) Find(space, local string) *Node {
	if n.XMLName.Space == space && n.XMLName.Local == local {
		return n
	}
	for i := range n.Nodes {
		if found := n.Nodes[i].Find(space, local); found != nil {
			return found
		}
	}
	return nil
}
```

Python's `xcap.py` gets the same descendant-search behavior from `lxml`
xpath, normalizing a bare relative path onto the descendant axis:

```python
def find(node, path):
    if node is None:
        return None
    if not path.startswith("."):
        path = ".//" + path
    r = node.xpath(path, namespaces=NS)
    return r[0] if r else None
```

Both keep a small map of the five namespaces the HAS9900 payload actually
uses (§4.5's `raw_xml`, unwrapped):

| Prefix | URI |
|---|---|
| `soapenv` | `http://schemas.xmlsoap.org/soap/envelope/` |
| `has` | `http://www.protocolhermit.com/HAS` |
| `xcap` | `http://uri.etsi.org/ngn/params/xml/simservs/xcap` |
| `urn` | `urn:ietf:params:xml:ns:common-policy` |
| `ext` | `http://www.protocolhermit.com/IMS/HAS9900/extension` |

### 5.3 Locate the payload through the SOAP wrapper

`raw_xml` arrives wrapped in a SOAP envelope whose exact intermediate
element names are not part of the contract — only the generic search from
§5.2 makes this safe to ignore. Both reference handlers locate the real
payload the same way `mm_profile_parse()` locates `simservs`: search for
the element by name, anywhere in the tree, and don't care what's above it.

```python
root = xcap.parse(raw_xml)
services = xcap.find(root, ".//xcap:MMTelServices")
if services is None:
    return action_plan([])   # no recognizable payload -- degrade, don't error
```

Malformed XML (`raw_xml` that doesn't parse at all) and a missing
`MMTelServices` element are handled identically: return an empty plan, not
an HTTP error. A single bad payload should never turn into a rejected call
via `FAIL_CLOSED` (§6.5, §8.4) just because a handler panicked.

### 5.4 The three demonstrated use cases

Each is a self-contained example of "find the vendor's real structure,
decide, emit actions" — use them as the template for a fourth use case.

**OIR** (§2.4's callout: this is *not* the same element the C parser reads).
The real path is `xcap:complete-originating-identity-restriction` →
`xcap:originating-identity-presentation-restriction[@active="true"]` →
`xcap:default-behaviour == "presentation-restricted"` — there is no
`<CustomOIR>` tag anywhere in the schema, despite that name appearing in
some early project notes.

```go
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
```

This is precisely the field the C parser reads the `active` flag from but
**ignores the `<default-behaviour>` child of** (§2.2) — the hook is where
that value finally gets honoured.

**Billing/CDR tagging.** `MMTel-extension` → `basic-part` →
`{charge-source-code, first-level-bill-group, second-level-bill-group,
call-source-code}` — one `EXPORT_VARIABLE` per populated field (§6.2), so
the values survive the bridge into the B-leg CDR. §5.6 covers the `"?"`
placeholder these fields sometimes carry.

**Distinctive ringing.** `ext:complete-distinctive-ringing` →
`ext:distinctive-ringing[@active]` → `urn:ruleset`, matched against the
caller's identity (§5.5), yielding an `ext:ringing-pattern` text value that
becomes an `Alert-Info` header. This is deliberately the vendor's *own*
extension, not the module's built-in `<customized-alerting-tone>` (§2.2's
callout) — it demonstrates a TS 24.182 feature added with zero C changes.

### 5.5 The common-policy ruleset grammar — implemented scope

The design spec's problem statement describes the real common-policy
grammar as "16 condition types × 8 action types, recursive." **That full
grammar is never enumerated anywhere in this repository or the spec** — no
document lists all 16 condition types. Building speculative handlers for
conditions nobody has specified would be guessing, not implementation.

Both reference handlers' evaluators (`common_policy.go`/`common_policy.py`)
implement exactly the two condition shapes the distinctive-ringing use case
(§5.4) actually needs:

```python
def eval_ruleset(ruleset, caller_uri: str):
    """Returns the <urn:actions> node of the first matching rule, or None."""
    for rule in xcap.findall(ruleset, "urn:rule"):
        cond = xcap.find(rule, "urn:conditions")
        if _conditions_match(cond, caller_uri):
            return xcap.find(rule, "urn:actions")
    return None

def _conditions_match(cond, caller_uri: str) -> bool:
    if cond is None:
        return True                                    # empty/missing <conditions> matches unconditionally
    identity = xcap.find(cond, "urn:identity")
    if identity is None:
        return True
    if xcap.find(identity, "urn:many") is not None:
        return True                                     # wildcard
    return any(xcap.attr(one, "id") == caller_uri
               for one in xcap.findall(identity, "urn:one"))  # exact SIP URI match
```

This is a deliberate, documented ceiling, not an oversight: `<urn:one
id="..."/>` (exact match) and `<urn:many/>` (wildcard) are what the sample
document's two rules use. **Extending it is a one-branch addition** — add
a case to `_conditions_match`/`conditionsMatch` when a rule using `sphere`,
`validity`, or another RFC 4745 condition type actually shows up. An empty
or absent `<urn:conditions>` matches unconditionally, per common-policy
semantics — worth remembering if a "why did this rule fire for everyone"
question comes up.

### 5.6 Handling `"?"` placeholders

The ProtocolHermit sample document uses a literal `"?"` as a WSDL-template
placeholder for a field that wasn't populated. **Treat it as absent, not
as the literal two-character string.** This is centralized in one helper
in both reference handlers so every caller gets it for free:

```go
func Text(n *Node) string {
	if n == nil {
		return ""
	}
	v := strings.TrimSpace(n.Content)
	if v == "?" {
		return ""
	}
	return v
}
```

A billing field that reads `"?"` should be skipped, not exported as the
string `"?"` or as an empty-but-present `EXPORT_VARIABLE` — this is why
the billing use case in §5.4 emits three actions from a four-field source
document, not four.

---

## 6. What to return — the response contract

### 6.1 Response shape, and the null-vs-empty-array trap

```json
{ "actions": [ /* zero or more action objects, in the order to execute them */ ] }
```

**`actions` must always be present as a JSON array, even when it's
empty.** `mm_hook_json_parse_plan()` on the C side type-checks `actions`
as a cJSON array; a `null` value or a missing key both fail that check and
the whole plan is discarded — the fail policy engages (§6.5, §8.4) exactly
as if the handler had returned garbage.

This is a real footgun in at least one language: Go's `json.Marshal` of a
`nil` slice produces `"actions":null`, not `"actions":[]`. Both reference
handlers guard against it explicitly — Go by seeding a non-nil empty slice
before any conditional path can return early:

```go
func BuildPlan(req HookRequest) ActionPlan {
	actions := []Action{}          // never `var actions []Action` -- that stays nil
	if req.UserData == nil || req.UserData.RawXML == "" {
		return ActionPlan{Actions: actions}
	}
	// ... every other return path also reuses this same non-nil slice
}
```

Python's `json.dumps` doesn't have this quirk (an empty `list` always
serializes to `[]`), but the reference handler still tests for it explicitly
because it's the single most consequential correctness detail in the whole
contract — a telemetry-only plan that accidentally becomes `null` silently
breaks every call the hook is attached to.

### 6.2 Action catalogue

Every action is one flat JSON object with a `"type"` discriminator naming
the operation directly — this is a flattened projection of the normative
protobuf `oneof` (`proto/mmtel_hook.proto`), chosen because it reads better
by hand than nested protobuf-JSON and is what handler authors actually
write.

| Type | Terminal? | Fields | Effect |
|---|---|---|---|
| `CONTINUE` | Terminal | — | Pipeline proceeds normally. |
| `DROP` | Terminal | — | Hangs up (`CALL_REJECTED`), no SIP response body. At `ON_RESPONSE` this means "hang up now," not "suppress the already-sent response." |
| `REJECT` | Terminal | `code` (400–699), `reason` | `respond` with code + reason, then hangup. Use `REDIRECT` for 3xx, not this. |
| `FORWARD` | Terminal | `target` | Sets `mmtel_hook_forward`; `mm_services_route()` prefers it over its own CDIV target (§7.2). |
| `REDIRECT` | Terminal | `target`, `code` (default 302) | `redirect` app. |
| `PLAY_MEDIA_THEN_CONTINUE` | Terminal | `media` (path relative to `hook-media-dir`, or `tone_stream://`) | Plays media, then the pipeline proceeds. Absolute paths, `..` and other schemes are refused (logged; call continues without playback). |
| `ADD_HEADER` | No | `name`, `value` | `sip_h_<name>` channel variable — the same idiom `mm_services.c` itself uses, so hook-set headers behave identically to ones the pipeline sets. |
| `MODIFY_HEADER` | No | `name`, and either `value` or (`regex`, `replace`) | `sip_rh_<name>`. Regex form runs PCRE against the header's current value. |
| `REMOVE_HEADER` | No | `name` | `sip_rh_<name>` set empty. |
| `SET_VARIABLE` | No | `key` (or `name`), `value` | A-leg channel variable only. |
| `EXPORT_VARIABLE` | No | `key` (or `name`), `value` | Survives the bridge — appears in the B-leg and the CDR. |
| `ADD_BODY_PART` | No | `content_type` (or `name`), `body` (or `value`) | Attaches a MIME part to the outbound INVITE via a stacked `sip_multipart` variable — FreeSWITCH's real multipart-INVITE mechanism. |
| `MODIFY_SDP` | No | `body` (or `target`) — a **sink token**, not SDP text | **Not an SDP rewrite.** `bypass_media=true` means `mod_mmtel` never owns the SDP (§7.3). Requests a recording tap by token, forcing the full-media anchor and writing to `<media-sink-dir>/<token>-<uuid>.wav`. With no `media-sink-dir` configured, the tap logs a gap and the call is unaffected. |

**Field-name aliasing is real and non-obvious** — the C-side JSON parser
(`mm_hook_json.c`) accepts more than one key for several fields, in this
priority order, so pick whichever your JSON library makes most natural:

| Struct field | Accepted JSON keys, in order | Used by |
|---|---|---|
| name | `name` → `key` → `content_type` | header actions / variable actions / `ADD_BODY_PART` |
| value | `value` → `reason` → `body` | most actions / `REJECT` / `ADD_BODY_PART` |
| target | `target` → `media` | call-control actions / `PLAY_MEDIA_THEN_CONTINUE` — **and** `MODIFY_SDP` reads its sink token from `body` into this same field, gated on `type == MODIFY_SDP` so it never collides with `ADD_BODY_PART`'s own use of `body` |

The spec's own examples always use the *first* alias in each row
(`"name"`, `"value"`, `"target"`, `"key"` for variables) — that's what
both reference handlers emit, and what a new handler should emit too. The
aliases exist for tolerance, not as an equally-valid style choice.

### 6.3 Terminal actions and ordering

Actions execute strictly in array order; `mod_mmtel` never reorders,
deduplicates, or optimizes. **Exactly one terminal action may appear, and
it ends the plan** — anything listed after it is logged and ignored, not
executed. **An absent terminal action means implicit `CONTINUE`** — a
telemetry-only plan (§6.2's `EXPORT_VARIABLE`-only example) needs no
boilerplate `CONTINUE` at the end. **A second terminal action makes the
whole plan malformed** — the handler disagreeing with itself is not
something to silently resolve; see §6.5.

### 6.4 Per-hook-point legality

An action that's syntactically valid can still be meaningless at a given
hook point — these are masked, not rejected: `mm_hook_apply()` no-ops an
illegal-at-this-point action, logged at DEBUG, never as an error.

| Action class | `ON_INVITE` | `PRE_ROUTING` | `PRE_ANSWER` | `ON_RESPONSE` | `POST_DIAL` |
|---|:---:|:---:|:---:|:---:|:---:|
| Header mutation (`ADD`/`MODIFY`/`REMOVE_HEADER`) | yes | yes | yes | yes¹ | no |
| `SET_VARIABLE` / `EXPORT_VARIABLE` | yes | yes | yes | yes | yes |
| `CONTINUE` / `REJECT` / `FORWARD` / `REDIRECT` / `PLAY_MEDIA_THEN_CONTINUE` | yes | yes | yes | no | no |
| `DROP` | yes | yes | yes | yes² | no |
| `ADD_BODY_PART` | yes | yes | yes | no | no |
| `MODIFY_SDP` | yes | yes | no³ | no | no |

¹ Not retroactive — the response that triggered the hook has already been
relayed. It sets outbound header variables for *subsequent* dialog
messages; a handler expecting to rewrite the 18x the caller already saw
will not get that.
² At `ON_RESPONSE` a response has already gone out; `DROP` maps to hanging
up the channel, not to suppressing a response already sent. `REJECT` is
illegal here for the same reason — there's nothing left to reject.
³ `ADD_BODY_PART` remains legal at `PRE_ANSWER` because FreeSWITCH supports
multipart on the outbound INVITE only, and all three synchronous points
precede that INVITE being built — but `MODIFY_SDP`'s anchor decision is
taken once, immediately after `PRE_ROUTING`, so by `PRE_ANSWER` that
window has already closed.

### 6.5 Validate-then-execute — and its explicit limit

The **entire plan** is parsed and validated (`mm_hook_plan_validate()`)
before any single action runs. One malformed action anywhere in the array
means **zero** actions apply, and the fail policy (§8.4) engages exactly as
if the handler had timed out. This is what "validate-then-execute" buys
you: a plan that adds then removes the same header gets exactly that (§6.3
ordering is honoured even when it looks redundant), but a plan with one bad
action doesn't get partially applied.

**This is not a rollback guarantee once execution begins.** A
`switch_channel_set_variable` failure mid-plan is logged and the plan
*continues* rather than unwinding actions already applied. "Atomic" here
means all-or-nothing *validation*, not distributed-transaction semantics —
nothing in this design promises to undo a header already written if a
later action in the same plan fails to apply.

Untrusted-input validation a handler should know about, since its response
is network input mod_mmtel treats as adversarial (full list in §8.6):
header names must be RFC 3261 `token` grammar and values must not contain
CR/LF (header-injection prevention), and `SET_VARIABLE`/`EXPORT_VARIABLE`
keys colliding with the `mmtel_*` namespace are rejected unless prefixed
`mmtel_hook_*` — a handler cannot overwrite pipeline state like
`mmtel_served_impu` by accident or otherwise.

### 6.6 Building a plan

Go — helper constructors keep the field-aliasing choice (§6.2) consistent
without hand-building maps at every call site:

```go
func AddHeader(name, value string) Action {
	return Action{Type: "ADD_HEADER", Name: name, Value: value}
}
func ExportVariable(key, value string) Action {
	return Action{Type: "EXPORT_VARIABLE", Key: key, Value: value}
}
```

```go
actions := []Action{}   // §6.1 -- never a nil var
actions = append(actions, BuildOIRActions(services, req.CallContext)...)
actions = append(actions, BuildBillingActions(services)...)
actions = append(actions, BuildRingingActions(services, req.CallContext)...)
return ActionPlan{Actions: actions}
```

Python — same pattern, plain dict builders:

```python
def export_variable(key: str, value: str) -> dict:
    return {"type": "EXPORT_VARIABLE", "key": key, "value": value}

def action_plan(actions: list) -> dict:
    return {"actions": actions}
```

```python
actions = []
actions += build_oir_actions(services, ctx)
actions += build_billing_actions(services)
actions += build_ringing_actions(services, ctx)
return action_plan(actions)
```

---

## 7. Bypassing default mod_mmtel behavior via hooks

Short answer: **partially, per call, at specific points — not globally, and
not for everything.** The internal engine cannot be switched off by a hook;
what a hook *can* do is preempt what happens next in the pipeline for the
call currently being processed, or override specific outputs a later step
would otherwise read.

### 7.1 What a hook can never do

**Disable `mm_profile.c`'s own parsing, or `mm_services.c`'s own
supplementary-service logic, as a subsystem.** Both run unconditionally,
for every call, whether or not any `cfg_hook` row is enabled — the design
spec states this as an explicit non-goal: *"Replacing mod_mmtel's own
supplementary services. The hook augments the pipeline; it does not
displace `mm_services.c`."* There is no action type, and no configuration
knob, that turns the internal CDIV/barring/OIR/CAT/etc. engine off. A hook
plan runs *alongside* it, not *instead of* it.

Concretely: even if a hook's plan does nothing but `EXPORT_VARIABLE` a
telemetry flag, the internal engine still independently parses whatever
`<simservs>` content it can find in the same `raw_xml` and still applies
its own decisions from that parse, for that same call, on its own schedule.

### 7.2 What a hook can do, per call

**Preempt later pipeline steps with a terminal action.** `PRE_ROUTING`
fires *after* number analysis but *before* the barring verdict (§3). A
`REJECT` or `DROP` returned at `PRE_ROUTING` ends the call there — the
internal barring check for that call never gets the chance to run, because
the call is already being torn down. This is a genuine per-call override
of "what would the built-in barring logic have decided," achieved by
short-circuiting the pipeline before that logic executes, not by disabling
it. The same applies to any internal step that would otherwise run *after*
whichever hook point fired the terminal action — check §3's position
column for the specific point you're using against the pipeline step you
want to preempt.

**Override a specific output a later step reads.** `FORWARD` is the
clearest documented example: it sets `mmtel_hook_forward`, and
`mm_services_route()` *explicitly prefers this over its own CDIV target*
(§6.2). CDIV's own condition matching (busy/no-answer/not-reachable, §2.2)
still determines *whether* a diversion happens — the hook doesn't disable
CDIV — but it can redirect *where* that diversion goes, for that call.

**Override headers the internal engine also sets.** `ADD_HEADER`/
`MODIFY_HEADER`/`REMOVE_HEADER` map onto the exact same `sip_h_<name>`/
`sip_rh_<name>` idiom `mm_services.c` itself uses (§6.2) — this is
deliberate, so a hook-set header behaves identically to one the pipeline
sets. §5.4's OIR example is the concrete case: the C parser reads the
`active` flag on `originating-identity-presentation-restriction` but
ignores its `<default-behaviour>` child (§2.2); a hook is where that
richer, vendor-schema decision finally gets enforced, by mutating the same
`From`/`P-Asserted-Identity`/`Privacy` headers the internal OIR logic would
otherwise leave alone.

**Add content the internal engine has no mechanism for at all**, like the
distinctive-ringing use case (§5.4/§2.4) — this isn't really "bypassing"
anything, since there's no built-in behavior to bypass; it's the hook
supplying a capability that doesn't exist in C.

### 7.3 What stays out of reach regardless of hook point or action

**The SDP/media plane.** `mod_mmtel` runs `bypass_media=true` by
architectural design — media flows end-to-end between the endpoints, and
the module never owns the SDP. `MODIFY_SDP` (§6.2) is explicitly **not** an
SDP-rewrite mechanism despite the name; it requests a recording tap by sink
token and forces the anchor needed for that tap, but it cannot redirect
media, insert a transcoder, or otherwise touch the actual session
description. There is no hook action that changes this — it's a fixed
architectural boundary, not a permissions gap a future action type would
close.

**Anything already executed and applied before the hook point ran.** A
hook cannot retroactively undo a decision the pipeline already committed
earlier in the same call — only steps that haven't run yet (§7.2) are
preemptible, and header mutation at `ON_RESPONSE` is explicitly documented
as non-retroactive for exactly this reason (§6.4, footnote 1): the response
that triggered the hook has already been relayed.

### 7.4 Choosing a hook point to override a specific behavior

1. Identify which internal pipeline step produces the behavior you want to
   change (§2's tables tell you *what* is decided; the design spec and
   `ARCHITECTURE.md`'s pipeline numbering tell you *when*).
2. Pick a hook point whose position (§3) is documented as running
   **before** that step, if you intend to preempt or redirect it.
3. Decide whether a terminal action (preempt entirely — §7.2's first case)
   or a non-terminal mutation (override one output, let the rest of the
   pipeline continue — §7.2's second/third case) matches what you actually
   want. A terminal action is a bigger hammer than most overrides need.
4. Remember §7.1: you are never disabling the internal logic itself, only
   racing it or overwriting what it would have produced, for this one call.

---

## 8. Configuration & operations

**[Operator]** This feature is entirely database-configured — there is no
`mmtel.conf` equivalent to migrate from, since it landed after the
DB-config split. **With no `cfg_hook` rows enabled, the feature is fully
inert and `mod_mmtel` behaves exactly as it does without this table.** Full
reference: [`CONFIGURATION.md` §2.15](CONFIGURATION.md#215-hook--external-policy-hook).

### 8.1 `cfg_hook` — one row per hook point

`point` ∈ `ON_INVITE`, `PRE_ROUTING`, `PRE_ANSWER`, `ON_RESPONSE`,
`POST_DIAL` (the same names §3's table and the JSON `hook_point` field
use). Absent or `enabled=0` leaves that specific point inert.

| Column | Default | Purpose |
|---|---|---|
| `enabled` | `0` | Master switch for this point. |
| `driver` | `http` | `http` (libcurl) or `none`. A `grpc` slot is reserved in the driver vtable but unimplemented in v1. |
| `url` | `''` | Handler endpoint. **Operator-configured only, never derived from call or profile content** — this is what keeps the SSRF surface closed. |
| `vendor` | `STANDARD_3GPP` | Sent verbatim as `user_data.vendor` (§4.5). |
| `timeout_ms` | `50` | Safety cap, not the latency target (§4.1). |
| `connect_timeout_ms` | `20` | TCP-connect ceiling for a cold connection. |
| `fail_policy` | `open` | `open` (`FAIL_OPEN`: proceed as if no plan) or `closed` (`FAIL_CLOSED`: reject with `fail_code`). |
| `fail_code` | `500` | SIP code used when `fail_policy=closed` and the hook fails or times out. |
| `header_allowlist` | `From,To,P-Asserted-Identity,Privacy` | §4.4. |
| `breaker_threshold` | `5` | Consecutive failures before the circuit breaker opens (`0` disables it). |
| `breaker_cooldown_secs` | `30` | How long the breaker stays open before one probe request. |
| `max_response_bytes` | `65536` | Hard cap in the curl write callback — an unbounded response body cannot exhaust module memory. |

```sql
INSERT INTO cfg_hook (point, enabled, driver, url, vendor, timeout_ms,
                       connect_timeout_ms, fail_policy, fail_code,
                       header_allowlist, breaker_threshold,
                       breaker_cooldown_secs, max_response_bytes) VALUES
  ('PRE_ROUTING', 1, 'http', 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT',
   50, 20, 'open', 500, 'From,To,P-Asserted-Identity,Privacy', 5, 30, 65536);
```

**A generation is rejected at load when `timeout_ms < connect_timeout_ms`**
— that combination guarantees any call needing a fresh connection fails,
so the config loader refuses the generation outright rather than silently
shipping a hook that can never succeed cold.

### 8.2 Module-wide scalars (`cfg_param`, `section='hook'`)

| Param | Default | Purpose |
|---|---|---|
| `pool-size` | `16` | Pre-initialised libcurl easy-handle pool size, shared via one `CURLSH` — needed to have any chance of hitting the warm-path latency figure (§4.1). |
| `worker-threads` | `4` | Threads in the async worker pool servicing `ON_RESPONSE`/`POST_DIAL`. |
| `queue-depth` | `1024` | Bound on the async dispatch queue. A full queue drops the request and increments a counter rather than blocking the shared FreeSWITCH event thread. |
| `media-sink-dir` | `""` | Directory for `MODIFY_SDP` recording taps (§6.2). Empty (the default) leaves taps inert: the action still validates, still forces the anchor, but nothing records and the gap is logged. |

### 8.3 Hot-reload boundaries

Per-point fields (`url`, `enabled`, `timeout_ms`, `connect_timeout_ms`,
`fail_policy`, `fail_code`, `header_allowlist`, `vendor`,
`max_response_bytes`) repoint live via `mmtel reload` — read fresh from the
generation on every hook invocation. `breaker_threshold`,
`breaker_cooldown_secs`, `pool-size`, and `worker-threads` are read once at
module load and need a restart (`unload mod_mmtel` / `load mod_mmtel`, or a
full FreeSWITCH restart) to change.

### 8.4 Fail policy

Per hook point. `FAIL_OPEN` (default) proceeds as if no plan were
returned — a handler that's down does not drop traffic. `FAIL_CLOSED`
rejects the call with `fail_code` (default 500). Mirrors the existing
`on-hss-failure`/`on-ocs-failure` shape elsewhere in the module. Choose
`FAIL_CLOSED` only for a point/handler pair where "no answer from the
handler" genuinely should mean "don't let this call through" — the default
assumption for a policy augmentation feature is that a silently-down
handler shouldn't take calls down with it.

### 8.5 Circuit breaker

One instance **per hook point**, so a broken handler at one point doesn't
trip the others. After `breaker_threshold` consecutive failures the
breaker opens and hooks are skipped entirely for `breaker_cooldown_secs` —
fail policy applied directly, no network call attempted — after which one
probe request either re-closes it or restarts the cooldown. Without this,
a hung handler makes every call pay the full `timeout_ms`.

### 8.6 Security boundaries checklist

The handler is a network peer and its response is untrusted input:

- **Header injection.** Names validated against RFC 3261 `token`; values
  rejected if they contain CR or LF (§6.5).
- **Response size.** Hard-capped via `max_response_bytes` (§8.1).
- **Channel-variable namespace.** Keys colliding with `mmtel_*` are
  rejected unless prefixed `mmtel_hook_*` (§6.5).
- **SSRF.** `url` is operator-configured, never derived from call or
  profile content (§8.1).
- **Outbound PII.** `header_allowlist` defaults to four headers, not every
  header on the channel (§4.4). The raw XML necessarily carries subscriber
  data — treat the hook channel as PII-bearing and secure it accordingly
  (TLS, network segmentation).
- **`FORWARD`/`REDIRECT` targets** reach the dialplan directly — a
  compromised handler can redirect calls. This is inherent to the feature
  (§7.2); the endpoint must be operator-controlled and network-restricted.

### 8.7 Diagnostics

`mmtel hook test <point> [impu]` issues a synthetic request (a fixed
minimal `call_context`, not derived from a live call) against the
configured endpoint and prints the request, the raw response, and the
parsed plan. It calls the driver directly, **bypassing the breaker and the
live counters**, so a manual diagnostic never perturbs `mmtel status`.

`mmtel status` includes a `hook:` block per point: `enabled`, `driver`,
`breaker=closed|open|half-open`, `trips`, `calls`, `fail`, `timeout`,
`rejected`, `avg_ms`/`max_ms` (successful calls only, so it reflects
warm-path latency, §4.1) — plus pool-wide `queued`/`dropped` for the async
worker pool.

### 8.8 Minimal enable-a-hook walkthrough

```sql
-- 1. Point a hook at PRE_ROUTING -- the primary integration point (§3) --
--    fail-open so a down handler never blocks calls.
INSERT INTO cfg_hook (point, enabled, driver, url, vendor, timeout_ms,
                       connect_timeout_ms, fail_policy, fail_code) VALUES
  ('PRE_ROUTING', 1, 'http', 'http://127.0.0.1:8090/hook', 'PROTOCOLHERMIT',
   50, 20, 'open', 500);

-- 2. Module-wide scalars, if not already set from a prior point.
INSERT INTO cfg_param (section, name, value) VALUES
  ('hook', 'pool-size',      '16'),
  ('hook', 'worker-threads', '4'),
  ('hook', 'queue-depth',    '1024');
```

```bash
mmtel reload            # per-point fields repoint live (§8.3)
mmtel hook test PRE_ROUTING +919876543210   # confirm the handler responds as expected
```

---

## 9. Reference implementations

Two independent, fully-tested implementations of everything in §§4–6, under
`contrib/hook-handlers/`:

```bash
# Go
cd contrib/hook-handlers/go
go build -o /tmp/mmtelhook_go . && /tmp/mmtelhook_go 8090   # POST /hook

# Python
cd contrib/hook-handlers/python
python3 -m pip install -r requirements.txt
python3 handler.py 8091   # POST /hook
```

Point `cfg_hook.url` (§8.1) at whichever one is running. Each implements a
generic namespace-aware XML tree (§5.2), a common-policy evaluator scoped
to two condition shapes (§5.5), and all three use cases (§5.4) — run their
own test suites (`go test ./...` / `pytest tests/`) to see the exact
request/response pairs each use case is built and tested against.

**`tests/peer/hook_peer.py` is a canned-response stub for the C-side
integration tests in `tests/run_integration.sh` — it is not, and was never
meant to be, a starting point for a real handler.** It picks one
hard-coded plan from a mode argument and does no XML parsing at all; the
two implementations under `contrib/hook-handlers/` are what a real handler
should be modeled on.

---

## 10. Quick-reference checklists

### For handler authors

- [ ] Reject `hook_version != 1` immediately, before touching anything else (§5.1).
- [ ] Treat a missing/empty `user_data`/`raw_xml` as "nothing to do," not an error — expected at `ON_INVITE` (§4.5).
- [ ] Search the XML tree generically by `(namespace, local-name)`; don't bind to a fixed structure that assumes today's schema (§5.2).
- [ ] Malformed XML degrades to an empty plan, never an HTTP 5xx (§5.3).
- [ ] Treat a literal `"?"` field value as absent (§5.6).
- [ ] `actions` is always a JSON array, never `null`, even when empty — check this explicitly if your language's serializer can silently emit `null` for an empty/nil collection (§6.1).
- [ ] Header actions use `"name"`; variable actions use `"key"` (§6.2) — match the spec's own examples, don't rely only on the alias table.
- [ ] At most one terminal action, at the end of the array (§6.3).
- [ ] Don't emit `mmtel_*`-prefixed variable keys unless prefixed `mmtel_hook_*` (§6.5) — they'll be rejected.
- [ ] `MODIFY_SDP`'s `body`/`target` field is a sink token, not SDP text (§6.2) — don't try to rewrite media through it.
- [ ] Check §6.4's legality matrix before assuming an action does something at a given hook point — illegal actions are silently no-op'd, not errored.

### For operators

- [ ] With no `cfg_hook` rows enabled, the feature is completely inert (§8) — safe to leave off.
- [ ] Default `fail_policy=open` unless you have a specific reason a down handler should block calls (§8.4).
- [ ] `header_allowlist` bounds outbound PII — don't widen it beyond what the handler actually needs (§4.4, §8.6).
- [ ] `url` must be operator-controlled and network-restricted — a compromised handler can redirect calls via `FORWARD`/`REDIRECT` (§8.6).
- [ ] `timeout_ms` must be ≥ `connect_timeout_ms`, or the config load is rejected outright (§8.1).
- [ ] `breaker_threshold`/`breaker_cooldown_secs`/`pool-size`/`worker-threads` need a module restart to change — everything else repoints live via `mmtel reload` (§8.3).
- [ ] Use `mmtel hook test <point>` to validate a handler before flipping `enabled=1` in production — it doesn't touch live counters or the breaker (§8.7).
- [ ] `POST_DIAL` frequently fires as a no-op because the channel is already torn down by the time the async worker picks it up — don't rely on it for reliable post-call notification (§3).

