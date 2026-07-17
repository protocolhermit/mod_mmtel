# mod_mmtel

FreeSWITCH module acting as an IMS MMTel AS (control plane, bypass media):
Huawei-style number analysis (multi DN-set, call-source ⊕ P-Access-Network-Info
location resolution, O(1) lookup at 100k+ DNs), Sh subscriber profiles via
[mod_diameter](../mod_diameter) with Redis caching, supplementary services
(CDIV, OIP/OIR, barring/ACR), and session-based Ro online charging.

Design spec: `docs/superpowers/specs/2026-07-12-mod-mmtel-phase1-design.md`.

## Dependencies

    sudo apt-get install -y libhiredis-dev redis-server sipp
    # plus mod_diameter built and installed (sibling repo)

## Build and Install

    make
    sudo make install     # copies mod_mmtel.so to the FreeSWITCH modules dir

Load in `modules.conf.xml`: `<load module="mod_diameter"/>` then `<load module="mod_mmtel"/>`.

## Configuration

`mmtel.conf` section — served from static XML or mod_xml_curl (identical code
path via `switch_xml_open_cfg`); the resolved XML is cached in Redis
(`mmtel:config:xml`) and used as boot fallback when the source is down.
See `tests/fs_sandbox/conf/freeswitch.xml` for a complete working example of
settings, `<number-analysis>` (location-resolution, local-dn-sets, plans).

`mmtel reload` = build + validate a whole new config generation, atomic swap,
refresh the Redis copy. In-flight calls finish on the generation they started
with. Broken config (bad regex, missing scscf-gateway) is rejected; the running
config keeps serving. Changing redis-* params requires a FreeSWITCH restart.

A `<registration>` block tunes the registration-state store:

    <registration>
      <param name="reg-default-expires" value="3600"/>   <!-- used when a REGISTER omits Expires -->
      <param name="dialog-count-ttl"    value="14400"/>   <!-- self-heal ceiling for a missed decrement -->
    </registration>

Call-forwarding-on-not-reachable (CFNRc) is a `<communication-diversion>` rule with a
`<not-reachable/>` condition in the subscriber's simservs profile:

    <rule id="cfnrc"><conditions><not-reachable/></conditions><target>sip:vm@ims.test</target></rule>

## API

    mmtel status
    mmtel reload
    mmtel flush_cache [impu]
    mmtel analyze <number> [calling|called] [call-source=<cs>] [pani=<hdr>]
    mmtel register <impu> contact=<uri> [expires=N gruu=<uri> q=<0..1> call-id=<id> associated=<impu,impu>]
    mmtel unregister <impu> [contact=<uri>]
    mmtel reg <impu>

`register`/`unregister`/`reg` drive the registration-state store (below). A
third-party SIP REGISTER arriving on the isc profile is ingested automatically via
the `sofia::register` event; the API path exists for tests, the voicemail server,
and any 3rd-party trigger. `expires=0` deregisters that contact.

## Dialplan

    <action application="mmtel_inbound" data="direction=orig|term"/>

The app runs profile fetch -> number analysis -> barring/ACR/OIR -> CDIV
originate loop via the `scscf-gateway` -> Ro CCR-I/U/T charging.

## Testing

    tests/run_integration.sh      # full suite (needs redis-server, sipp, peer venv)
    tests/run_valgrind.sh         # leak gate for one routed+charged call

The Diameter test peer reuses mod_diameter's Python venv
(`../mod_diameter/tests/peer/setup_venv.sh` to create it).

The integration suite drives an on-box SIP loopback (sipp → isc profile → `scscf`
gateway → term profile → callee). A UAC `BYE` does not propagate across the on-box
gateway hop, so the charging scenarios end calls with `hupall` (a genuine hangup that
fires `CHANNEL_HANGUP_COMPLETE`). This is a sandbox-loopback artifact, not a product
teardown path: `mm_services_route` sets `hangup_after_bridge=true`, so a real caller
`BYE` on the access leg releases the call normally. Add a two-party (non-loopback)
integration test to cover BYE-driven teardown end to end.

## Operational notes / known limitations

- **`on-ocs-failure=continue` is fail-open by design.** When a CCR-Initial cannot be
  confirmed and the policy is `continue`, the call proceeds *without* an active charging
  session (`mmtel_charging_started` stays unset), so no CCR-Terminate is sent. If the OCS
  actually opened a session for that CCR-I, it is left to the OCS's own timeout to reclaim
  — an accepted operator tradeoff of the fail-open policy. Use `terminate` (default) to
  release calls the OCS cannot authorize.
- **`max-diversions` bounds CFB/CFNR only.** Unconditional forwarding (CFU) is applied once
  before the diversion loop and is not counted against `max-diversions`; `max-diversions=0`
  therefore still honors CFU.
- **Ro charging assumes bypass-media signalling.** CCR-Terminate is driven by the
  `CHANNEL_HANGUP_COMPLETE` event (the signal-bridge leg is torn down before an inline hook
  could run); do not disable the event binding.
- **Changing `redis-*` settings needs a module reload/restart** — `mmtel reload` swaps the
  config generation but keeps the existing Redis connection pool.
- **Full-media anchor is used only for anchor-eligible subscribers.** The anchor pipeline
  (full-media originate via `mm_anchor`) is entered only when a subscriber's simservs
  profile carries at least one of `srvcc_eligible`, `tir_active`, `tip_subscribed`, or
  `ect_allowed`. All other calls continue on the existing `bypass_media` signal-bridge path.
  Profile flags are evaluated per-call from the Sh/Redis cache; no per-subscriber
  configuration is needed on the FreeSWITCH side beyond loading mod_mmtel.
- **SRVCC STN-SR must land on the owning node.** The anchor table is node-local (in-process
  hash). An STN-SR INVITE that arrives at a different cluster node yields a 305 Use-Proxy
  response pointing at the owning node's contact. In a Kamailio cluster, configure
  `dispatcher` or a consistent-hash route so the STN-SR URI resolves to the node that
  anchored the call. Single-node deployments are unaffected. Wrong-node behavior is tested
  via the `MM_SRVCC reject reason=no-call` path only (no cross-node integration test exists).
- **ECT AS-side barring is checked and logged but not enforced at the media plane** in this
  FreeSWITCH version. When `fire-transfer-events=true`, FreeSWITCH executes the REFER
  transfer concurrently with raising the `sofia::transferor` event — the AS cannot own the
  transfer exclusively. Conversely, `disable-transfer=true` prevents the event entirely,
  so the AS cannot observe the REFER at all. The implemented approach fires the barring
  decision to the log (`MM_ECT reject reason=barred`) and relies on the S-CSCF to re-apply
  barring when the transfer INVITE re-traverses it in real IMS. Use `disable-transfer=true`
  on the profile to silence the sofia event and rely wholly on S-CSCF enforcement.

- **Party-change CCR-Updates (SRVCC/ECT) require a pinned Session-Id.** They are emitted on the
  leg that carries `diameter_session_id` (the anchored access leg for ECT; the STN-SR leg after
  the SRVCC context-carry). A CCR-Update with no Session-Id is protocol-invalid and is
  deliberately **not** sent — you will see `MM_CHARGING ccr-u skipped … no-session-id` in the log
  instead. That marker is benign (e.g. a transfer of a call whose CCR-Initial never established a
  session), not an error.

## Emergency / MPS (SP7)

Sub-project 7 adds emergency-call classification, barring/charging bypass, and
Multimedia Priority Service (MPS) support to the terminating and originating pipelines.

### Configuration (`<emergency>` and `<priority>` blocks inside `mmtel.conf`)

```xml
<emergency service-urn-prefix="urn:service:sos"
           upstream-marker-var="sip_h_P-Emergency"
           charge="false">
  <!-- Optional static list: calls to these E.164 numbers are treated as emergency -->
  <numbers>
    <number value="112"/>
    <number value="911"/>
  </numbers>
</emergency>

<priority>
  <!-- Whitelisted Resource-Priority namespaces that grant MPS treatment.
       Only these namespaces are honored; any other value in Resource-Priority is ignored. -->
  <mps bypass-barring="true">
    <namespace value="wps.4"/>
    <namespace value="drsn.4"/>
  </mps>
</priority>
```

### Emergency classification — three signals (precedence order)

1. **Service URN** — the Request-URI or To: contains `urn:service:sos` (or any subtype
   prefix, e.g. `urn:service:sos.ecall` → subtype `sos.ecall`). Highest precedence.
2. **Config number list** — the dialled number matches an `<emergency><numbers>` entry
   (after plan analysis / E.164 normalisation).
3. **Upstream E-CSCF marker** — the channel variable named by `upstream-marker-var`
   (default `sip_h_P-Emergency`) is present and non-empty. Lowest precedence; set by an
   upstream E-CSCF that has already authorized the emergency origin.

Any emergency signal sets `mmtel_emergency=<sos|sos.ecall|…>`.

MPS is detected independently: if a `Resource-Priority` header contains a whitelisted
namespace, `mmtel_mps=<namespace>` is set.

When both emergency and MPS signals are present, **emergency wins** (un-charged treatment).

### Emergency vs MPS behavior in the pipeline

| | Emergency | MPS |
|---|---|---|
| Sh profile fetch | runs unchanged (IMSI needed for CDR) | runs unchanged |
| Outgoing barring / ACR | **bypassed** | bypassed if `bypass-barring="true"` |
| Ro charging (CCR-I/U/T) | **skipped** — `MM_CHARGING skipped reason=emergency` | normal Ro charging applies |
| `Resource-Priority` egress | carried on the originate if set | carried on the originate |
| Log markers | `MM_EMERG class=…`, `MM_PIPE emerg=<sos>/mps=-` | `MM_MPS ns=…`, `MM_PIPE mps=<ns>` |

### Debug API

    mmtel emerg <urn|number|channel-var-value>

Classifies the argument against the current config and returns
`class=<emergency|mps|none> subtype=<ecall|…> ns=<…>`.  Use it to verify
the config produces the expected classification before going live.

    mmtel status

Reports emergency/MPS counters on the `emerg:` line:
`sessions=<n> bypassed=<n> uncharged=<n> mps=<n>`.

### Accepted limitations

- **No active-call preemption.** Emergency treatment means marking + barring bypass +
  expedited routing only. Existing calls are not torn down to free capacity. A preemption
  policy requires a node-level capacity metric that the bypass AS architecture (no media
  plane) lacks; wire it into a future media-aware node controller.
- **"Front of queue" is degraded.** There is no admission queue in this AS; priority is
  delivered by the `Resource-Priority` header in the egress INVITE (carried to the S-CSCF)
  plus the `MM_EMERG`/`MM_MPS` markers for local bypass. FreeSWITCH does not reorder
  pending sessions by priority.
- **Trust boundary relies on the upstream E-CSCF/S-CSCF** for RFC 4412 authorization.
  The namespace whitelist (`<namespace>` entries) bounds which `Resource-Priority` values
  are honored; any value outside the whitelist is silently ignored. However, a spoofed
  `Resource-Priority` that matches a whitelisted namespace receives priority + barring
  bypass — but is **still billed** (no CCR skip) unless it also triggers an emergency
  URN or number match (which is E-CSCF-gated in a real deployment). Un-charged treatment
  therefore requires an emergency URN/number signal, not just a `Resource-Priority` header.

## Identity extras (SP6)

Sub-project 6 adds wildcard IMPU resolution, LNP dipping, and ENUM egress-target
lookup to the terminating pipeline.

### Configuration (`<identity>` block inside `mmtel.conf`)

```xml
<identity>
  <!-- Wildcard IMPU: on exact profile miss, test each pattern against the served IMPU.
       First match adopts the canonical profile (enterprise umbrella, etc.). -->
  <wildcards>
    <wildcard match="^sip:\+91119\d{4}@" impu="sip:enterprise-acme@ims.test"/>
  </wildcards>

  <!-- LNP / ENUM dipping.
       mode="local"   : resolve from the static <map> table + Redis overrides (production default).
       mode="external": stub seam — logs "MM_RESOLVE <lnp|enum> mode=external not-configured" and
                        falls back to the local table. Wire your real LNP/DNS-NAPTR client here. -->
  <resolve mode="local">
    <!-- enabled + trigger-categories are ATTRIBUTES of <lnp>/<enum>. A called number whose
         category (after plan analysis) is in trigger-categories is dipped; empty = all. -->
    <lnp enabled="true" trigger-categories="national">
      <!-- normalized E.164 -> routing number; Redis key mmtel:lnp:<e164> overrides a static <map> -->
      <map e164="+919876543210" rn="+911150042042"/>
    </lnp>
    <enum enabled="true" trigger-categories="international">
      <!-- E.164 -> routable SIP URI; Redis key mmtel:enum:<e164> overrides a static <map> -->
      <map e164="+16502530000" uri="sip:+16502530000@carrier.example;user=phone"/>
    </enum>
  </resolve>
</identity>
```

### API

    mmtel resolve <number> [calling|called] [call-source=<cs>] [pani=<hdr>]

Returns `mode=<local|external> lnp rn=<e164> npdi=<0|1> enum uri=<uri> hit=<lnp|enum|both|none>`.

    mmtel status

The `resolve:` line reports `mode=<local|external> lnp=<n>(<cap>) enum=<n>(<cap>) wildcards=<n>`.

### `mode="external"` seam

When `<resolve mode="external">` is configured, the module logs
`MM_RESOLVE lnp mode=external not-configured` (or the ENUM equivalent) and falls
through to the local table. This is the designed integration point for a production
LNP/DNS-NAPTR backend: replace the stub branch in `mm_resolve.c` `mm_resolve_external`
with an HTTP/gRPC call to your carrier lookup service.

### Fail-open and trust boundary

All dip failures are fail-open: a lookup error leaves `rn` empty and the call proceeds
unmodified. Input numbers are sanitised before lookups:
- `digits_only()` strips everything except `[+0-9]` before a Redis key is formed (prevents
  key injection).
- `uri_safe()` validates that a Redis-supplied ENUM URI contains only printable ASCII
  without dial-string metacharacters (`{},` and friends) before it reaches `switch_ivr_originate`.
  An unsafe URI is rejected (`MM_RESOLVE enum rejected unsafe`) and the call falls through
  to the plain-number route.

### Upstream npdi carry

When the inbound `tel:` URI already carries `rn=…;npdi=yes` (upstream LNP already
performed), `mm_resolve_run` short-circuits, adopts the upstream RN as the LNP result
(`hit=lnp`), and skips a redundant dip. The channel var `mmtel_original_callee` holds
the original dialled DN for CDR correlation.

### Registration state & multi-device (sub-project 5)

- **Registration state lives only in Redis** (`mmtel:reg:<impu>`, `mmtel:dlg:<impu>`); no
  per-subscriber state is held in module RAM. A third-party SIP REGISTER on the isc profile is
  mirrored to Redis via the `sofia::register`/`::unregister`/`::expire` event binds; the
  `mmtel register` API is the equivalent programmatic trigger.
- **The SIP REGISTER event carries neither P-Associated-URI nor a GRUU** in this FreeSWITCH
  build (established empirically — see `SPIKE_FINDINGS.md` S-REG). Therefore **implicit
  registration sets** (fan-out to associated IMPUs) and **GRUU targeting** are available **only
  through the API** `associated=`/`gruu=` parameters, not from an ingested SIP REGISTER. A
  SIP-registered contact has an empty GRUU and is targeted by its contact URI.
- **Multi-device forking stays on the bypass fast path.** When a terminating call's served IMPU
  has ≥1 live registered contact, the primary attempt forks (native parallel `switch_ivr_originate`
  through the `scscf` gateway, one target per contact, first-answer wins). Forking is
  signaling-plane only — media stays `bypass_media` for the winner, and a call with **no**
  registration record (`MM_REG_UNKNOWN`) routes exactly as before (single originate). The
  answered-elsewhere `CANCEL` carries `Reason: SIP;cause=200;text="Call completed elsewhere"`
  **natively** via mod_sofia's LOSE_RACE handling (best-effort; `ignore_completed_elsewhere=true`
  would suppress it).
- **CFNRc fires only on `MM_REG_UNREACHABLE`** — a registration record that exists but has zero
  live contacts (a fully-deregistered subscriber; the record is retained as an empty blob for
  300s after the last contact drops). A subscriber with **no** record at all is `MM_REG_UNKNOWN`
  and routes normally, so a Redis outage (which also reads as UNKNOWN) never triggers CFNRc/480.
- **CW true-busy** gates the call-waiting indication on the per-IMPU active-dialog count: the
  waiting `Alert-Info` is offered only when the callee is genuinely on another call; a busy
  callee without CW gets `486`. Consequently CW suppresses CFB only when the callee is actually
  busy (an idle callee's `486` diverts via CFB as before).
- **MWI targets the registered contact/GRUU**, falling back to the bare IMPU when the subscriber
  has no live registration.
- **Contact URIs are sanitized before use** (`contact_normalize_safe`, modeled on `prbt_code_safe`).
  A registered contact — from a SIP REGISTER (which arrives as a name-addr `"" <sip:…>`) or the
  API — is normalized to its bare `sip:/sips:/tel:` addr-spec and rejected if it contains any
  FreeSWITCH dial-string metacharacter (`, | { } [ ] < > \ ' "` or whitespace), so a hostile or
  malformed contact cannot inject an extra originate leg or break the fork dial-string. Rejected
  contacts are dropped with `MM_REG reject … reason=unsafe` and never stored. `<media>`/config
  values remain operator-trusted (unchanged).
- **Accepted simplifications** (see the sub-project 5 section of `HANDOFF.md`): the REGISTER
  read-modify-write is not atomic across concurrent re-REGISTERs for the same IMPU; implicit-set
  fan-out is a per-IMPU `SETEX` loop rather than Redis pipelining; the dereg-retention window
  (`MM_REG_DEREG_RETAIN_S`, 300s) and the fork endpoint buffer are fixed constants; an
  `sofia::expire`/`::unregister` event with no contact clears the whole IMPU registration.
