# mod_mmtel

FreeSWITCH module acting as an IMS MMTel AS (control plane, bypass media):
ProtocolHermit-style number analysis (multi DN-set, call-source ⊕ P-Access-Network-Info
location resolution, O(1) lookup at 100k+ DNs), Sh subscriber profiles via
[mod_diameter](https://github.com/protocolhermit/mod_diameter) with Redis caching, supplementary services
(CDIV, OIP/OIR, barring/ACR), session-based Ro online charging, and
SRVCC variants (reverse, emergency/EATF, video, alerting-phase).

See `docs/ARCHITECTURE.md` and `docs/FEATURES.md` for the design.

## Dependencies

    sudo apt-get install -y libhiredis-dev libcurl4-openssl-dev redis-server sipp
    # plus mod_diameter built and installed (sibling repo: https://github.com/protocolhermit/mod_diameter)

## Build and Install

    make
    sudo make install     # copies mod_mmtel.so to the FreeSWITCH modules dir

Load in `modules.conf.xml`: `<load module="mod_diameter"/>` then `<load module="mod_mmtel"/>`.

## Security prerequisites

- **Restrict who can send requests to the AS.** mod_mmtel trusts the identity, access-network, priority and
  charging data the S-CSCF puts in the INVITE and does not authenticate callers, so apply a FreeSWITCH ACL
  (`apply-inbound-acl`, list with `default="deny"`) to every inbound Sofia profile (`isc`, `i2-msc`, ...) that
  allows only your S-CSCF / IBCF / MSC nodes, and firewall the SIP ports as well. Setup and verification:
  [docs/INSTALLATION.md §8.3](docs/INSTALLATION.md#83-sip-profile-and-dialplan-isc-from-the-s-cscf).
- **Media paths.** Subscriber-provisioned ringback codes are confined to `prbt-media-dir` (or `tone_stream://`);
  hook `play_media_then_continue` targets are confined to `hook-media-dir` (or `tone_stream://`); operator-configured announcements are trusted and used as given. See
  [docs/CONFIGURATION.md §2.8](docs/CONFIGURATION.md#where-media-files-come-from-and-what-confines-them).

## Configuration

Two sources. `mmtel.conf` is a bootstrap stub: Redis connectivity, the
optional `<ha>` block, and two DSNs (`<config>` for module configuration,
`<number-analysis>` for digit analysis) — served from static XML or
mod_xml_curl (identical code path via `switch_xml_open_cfg`). Everything else
(core settings, media/announcements, identity, emergency/MPS, roaming, LI,
STIR, IM-SSF, registration) lives in the configuration database (schema:
`sql/cfg_schema.sql`, sample: `sql/cfg_sample.sql`); the resolved row-set is
cached in Redis (`<prefix>:config:rows`) and used as boot fallback when the
database is down. See `docs/CONFIGURATION.md` for the full parameter
reference and `tests/fs_sandbox/conf/freeswitch.xml` for a complete working
example.

`mmtel reload` = build + validate a whole new config generation from both
`mmtel.conf` and the database, atomic swap, refresh the Redis copy. In-flight
calls finish on the generation they started with. Broken config (bad regex,
missing scscf-gateway) is rejected; the running config keeps serving. Redis
connectivity is bound once at module load — changing `redis-*` params or
`<ha>` requires a FreeSWITCH restart even though `mmtel reload` re-reads
`mmtel.conf` itself.

A `<registration>` block tunes the registration-state store:

    <registration>
      <param name="reg-default-expires" value="3600"/>   <!-- used when a REGISTER omits Expires -->
      <param name="dialog-count-ttl"    value="14400"/>   <!-- self-heal ceiling for a missed decrement -->
    </registration>

An `<ics>` block enables ICS I2/Gm CS-origination recognition:

    <ics>
      <param name="msc-server-trunk" value="i2-msc"/>   <!-- trusted sofia profile for MSC-Server-originated (I2) traffic -->
    </ics>

`cs-gateway` (top-level `<settings>` param, alongside `scscf-gateway`) enables T-ADS: when set, a
terminating call to an unreachable or never-registered served user breaks out to the CS domain
(Request-URI rewritten to the served user's E.164, routed via this gateway) instead of CFNRc/480.
Leaving `cs-gateway` unset disables T-ADS entirely (pre-ICS behavior, byte-for-byte).

Call-forwarding-on-not-reachable (CFNRc) is a `<communication-diversion>` rule with a
`<not-reachable/>` condition in the subscriber's simservs profile:

    <rule id="cfnrc"><conditions><not-reachable/></conditions><target>sip:vm@ims.test</target></rule>

## API

    mmtel status
    mmtel reload
    mmtel na-sync
    mmtel cfg-sync
    mmtel flush_cache [impu]
    mmtel analyze <number> [calling|called] [call-source=<cs>] [pani=<hdr>]
    mmtel register <impu> contact=<uri> [expires=N gruu=<uri> q=<0..1> call-id=<id> associated=<impu,impu>]
    mmtel unregister <impu> [contact=<uri>]
    mmtel reg <impu>
    mmtel ha probe

`mmtel na-sync` and `mmtel cfg-sync` are aliases: both run the same
revision-gated sync cycle used by the debounced live-update path, immediately
rather than waiting for the next `poll-interval`/pub-sub-driven tick. Each
call checks and rebuilds whichever of the configuration and number-analysis
databases has a newer revision than the loaded generation — neither command
is scoped to just one, and a database whose revision hasn't advanced is left
untouched (not force-rebuilt). Use `mmtel reload` for an unconditional
rebuild regardless of revision.

`mmtel ha probe` (SP12) forces a primary-cluster re-probe and, if the primary
answers while the module is serving DR, fails back to primary. See "HA clustering
+ DR (SP12)" below.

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
- **LI content-of-communication (X3) is unavailable for I2-originated calls.** An I2 leg is
  signaling-only (no local media for mod_mmtel to anchor or fork), so only IRI (X2, signaling
  metadata) is possible for these calls even under an active warrant with `scope=iri+cc`.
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
- **SRVCC transfers a held call alongside the active one.** The anchor table holds up to two
  sessions per IMPU (one active + one held, e.g. a call-waiting/consultation-hold pair); hold
  state is tracked from `CHANNEL_HOLD`/`CHANNEL_UNHOLD`. A single STN-SR swaps the active call's
  remote to the CS access leg and re-anchors the held call (its remote stays parked, its old PS
  access leg is BYE'd), emitting one CCR-U per call — the log reads `MM_SRVCC swap … sessions=2
  old_bye=2` and `MM_SRVCC held-anchor …`. After handover, an unhold on the shared CS leg swaps
  the parked and active remotes (`MM_SRVCC retrieve …`). A lone anchored call transfers whether
  or not it is on hold; three or more concurrent sessions on one IMPU are capped at the two most
  recent (`MM_ANCHOR cap …`). `mmtel anchors` lists each slot (`slotN … active|held`).
- **ECT AS-side barring is checked and logged but not enforced at the media plane** in this
  FreeSWITCH version. When `fire-transfer-events=true`, FreeSWITCH executes the REFER
  transfer concurrently with raising the `sofia::transferor` event — the AS cannot own the
  transfer exclusively. Conversely, `disable-transfer=true` prevents the event entirely,
  so the AS cannot observe the REFER at all. The implemented approach fires the barring
  decision to the log (`MM_ECT reject reason=barred`) and relies on the S-CSCF to re-apply
  barring when the transfer INVITE re-traverses it in real IMS. Use `disable-transfer=true`
  on the profile to silence the sofia event and rely wholly on S-CSCF enforcement.

- **Party-change CCR-Updates (SRVCC/ECT) require a pinned Session-Id.** They are emitted on the
  leg that carries `diameter_session_id` (the anchored access leg for ECT; the STN-SR/CS leg for
  the active call after the SRVCC context-carry, and the held call's surviving **remote** leg for
  the held call). A CCR-Update with no Session-Id is protocol-invalid and is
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
- **Charging-driven hangup is now MPS-exemptible.** With `bypass-charging-deny="true"` on
  `<priority>`, an MPS-classified session no longer gets hung up when the OCS is unreachable or a
  CCR fails (CCR-I or the mid-call CCR-U quota tick). This does **not** cover an explicit `4012`
  (real credit-limit-reached) from a reachable OCS — that still denies/cuts off the call
  regardless of MPS classification or the flag; the AS does not override the OCS's own billing
  decision. Default is `false` (off): existing deployments see no behavior change unless they
  opt in.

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
- **Accepted simplifications**: the REGISTER
  read-modify-write is not atomic across concurrent re-REGISTERs for the same IMPU; implicit-set
  fan-out is a per-IMPU `SETEX` loop rather than Redis pipelining; the dereg-retention window
  (`MM_REG_DEREG_RETAIN_S`, 300s) and the fork endpoint buffer are fixed constants; an
  `sofia::expire`/`::unregister` event with no contact clears the whole IMPU registration.

## STIR/SHAKEN (SP8)

Sub-project 8 adds STIR/SHAKEN call authentication: STI-AS originating signing,
STI-VS terminating verification, and a spam-analytics reroute gate.

### Configuration (`<stir>` block inside `mmtel.conf`)

```xml
<stir mode="local">
  <param name="cert-cache-ttl" value="3600"/>          <!-- Redis SETEX for resolved certs -->
  <!-- STI-AS: sign outgoing PASSporTs with this EC P-256 private key; x5u is the public cert URL -->
  <as enabled="true" attest="A"
      signing-key="/tmp/mm_fs/stir/leaf.key"
      x5u="https://sti-ca.example/cert.pem"/>
  <!-- STI-VS: verify incoming Identity headers against a trust-store directory of CA roots -->
  <vs enabled="true"
      trust-store="/tmp/mm_fs/stir/ca_dir"
      iat-freshness="60" on-failure="mark">
    <!-- optional: operator-pinned cert(s) by x5u URL (local mode) -->
    <cert x5u="https://sti-ca.example/cert.pem" file="/tmp/mm_fs/stir/leaf.pem"/>
  </vs>
  <!-- Spam gate: reroute callers scoring >= threshold (redis mmtel:spam:<caller-e164>) -->
  <spam threshold="75"
        action="voicemail"
        target="sip:vm@ims.test"/>
</stir>
```

`mode="local"` — cert resolution uses the Redis cert cache + static trust-store chain
validate. `mode="external"` — the `mm_stir_cert_resolve` seam logs
`MM_STIR cert mode=external not-configured` and falls back to the local path; wire your
live HTTPS x5u fetch here.

### Three roles

- **STI-AS (originating sign)** — on every originating call whose caller TN is known,
  `mm_stir_sign()` builds an ES256 SHAKEN PASSporT (RFC 8555 / ATIS-1000074), signs it
  with the configured EC key, and pre-arms the `Identity` header on the egress originate
  via `mmtel_identity`. Attestation level is config-driven (`attest=A|B|C`); the TN is
  validated to be digits-only before use (`stir_digits` guard).

- **STI-VS (terminating verify)** — on every terminating call, `mm_stir_verify()` parses
  the inbound `Identity` header (if any), resolves the signing cert via the cert seam,
  validates the EC signature, and checks TN binding. The result is stamped as:
  - Channel variable `mmtel_verstat` = `passed` | `failed` | `no-tn-validation`
  - Log marker `MM_STIR verify verstat=<value>`

  **verstat never blocks a call** — it is informational only. All failure paths are
  fail-open: a parse error, cert-fetch failure, or signature mismatch sets verstat to
  `failed` (or `no-tn-validation`) and lets the call proceed.

- **Spam-analytics reroute** — before the normal term-side CDIV/barring logic, a Redis
  lookup `mmtel:spam:<caller-e164>` returns the caller's spam score. If the score is at
  or above the configured threshold (default 75) the call is rerouted to the spam target
  (e.g. voicemail) with `MM_STIR spam score=<n> action=<voicemail|…>`. Emergency calls
  (`mmtel_emergency` set) are exempt from the spam gate.

### Redis keys

- `mmtel:stir:cert:<x5u>` — cached DER-encoded signing cert for an x5u URI
  (TTL set by the issuer; used by `mm_stir_cert_resolve` in `mode=local`).
- `mmtel:spam:<caller-e164>` — spam score (integer) for a caller's E.164 number.
  Written by an external analytics feed; read by the spam gate on every terminating call.

### Debug API

    mmtel stir sign <orig-tn> <dest-tn>

Builds and signs a PASSporT for the given TNs against the running config. Returns the
full `Identity` header value (three base64url segments + `;info=<x5u>;alg=ES256;ppt=shaken`).
Use to verify the key/cert config before calls arrive.

    mmtel stir verify <identity-header> <dest-tn>

Verifies the given `Identity` header for the given destination TN. Returns
`verstat=<passed|failed|no-tn-validation> [reason=<token>]`. Pass `-` as the
identity header to exercise the `no-tn-validation` path.

    mmtel status

The `stir:` line reports `mode=<local|external> as=<on|off>/<attest> vs=<on|off>`
and counters `signed=<n> pass=<n> fail=<n> spam=<n>`.

### Enabling change

Link against `-lcrypto` (OpenSSL EC + ECDSA). `libcurl` and live HTTPS x5u fetch are
deferred to a follow-up; the `mode="external"` seam in `mm_stir_cert_resolve` is the
integration point.

### Accepted limitations

- **Live HTTPS x5u fetch is not implemented.** `mode="external"` is a stub seam that
  logs and falls through to the local trust-store. Production deployments need a
  `libcurl`-based fetch wired at the `mm_stir_cert_resolve` external branch.
- **`attest` level is config-driven, not derived from subscriber relationship.**
  ATIS-1000074 requires the SP to set A/B/C based on whether the SP controls the
  originating number. This implementation trusts the operator to configure the correct
  level; no per-call Sh profile check is performed.
- **verstat is stamped as a channel variable and log marker only.** Injecting verstat
  into the terminating UE's `P-Asserted-Identity` (coordinated with OIR/TIR privacy
  processing) is a documented follow-up; the call leg carries `mmtel_verstat` for
  downstream dialplan use but the PAI is not modified in this release.

## Roaming / LBO / RAVEL / TRF (SP9)

Sub-project 9 adds roaming-aware routing: LBO (Local Breakout), TRF (Transit Routing
Function), and a `mode="external"` seam for RAVEL/AS integration.

### Configuration (`<roaming>` block inside `mmtel.conf`)

```xml
<roaming mode="local" home-network-id="ims.homeplmn.example" default-policy="home">
  <!-- LBO: traffic is broken out locally via the VPLMN gateway -->
  <visited match="visitedplmn-a.example"
           policy="lbo"
           route="sofia/gateway/vplmn-a-brk/"/>
  <!-- TRF: route via transit; full-media anchor is required for bearer break-out -->
  <visited match="visitedplmn-b.example"
           policy="trf"
           route="sofia/gateway/vplmn-b-trf/"
           anchor="true"/>
</roaming>
```

Each `<visited>` entry's `match` is the visited-network id compared against the inbound
`P-Visited-Network-ID` (`*` is a catch-all). First match wins.

`mode="local"` — classification uses the `<visited>` table above.
`mode="external"` — the `mm_roam_classify` external seam logs
`MM_ROAM mode=external not-configured` and falls through to the local table; wire your
live RAVEL/AS query here.

`default-policy` is applied when no `<visited>` entry matches the inbound VPLMN. A
subscriber whose `roaming-allowed` profile flag is `false` is always forced to `home`,
regardless of the table.

**Opt-in by presence:** with **no `<roaming>` block**, roaming is fully inert — no
classification side effects, no `MM_ROAM` marker, no `roaming:` status line — byte-identical
to a pre-SP9 deployment.

### How it works

1. **Classify** — early in `mmtel_inbound_function`, `mm_roam_classify()` reads
   `sip_h_P-Visited-Network-Id` (or `mmtel_vplmn` for test/dialplan injection) and
   matches it against the `<visited>` table. (Returns `home` immediately, with no side
   effects, when no `<roaming>` block is configured.)
2. **Anchor** — if the matched policy sets `anchor="true"` (TRF) or the profile's own
   `mm_anchor_needs` fires, the call takes the SP3 full-media anchored path.
3. **Route** — `mm_services_route` uses `roam.route` as the egress target for LBO/TRF
   calls, logging `MM_ROAM egress route=<target> target=<callee>`.

### Log markers

- `MM_ROAM vplmn=<id> policy=<lbo|trf|home> route=<r> anchor=<0|1>` — per-call
  classification result (NOTICE level), emitted only when `<roaming>` is configured.
- `MM_ROAM mode=external not-configured` — external seam fires (stub log + fall-through).
- `MM_ROAM egress route=<r> target=<callee>` — LBO/TRF breakout originate dispatched.

### Debug API

    mmtel roam <visited-network-id> [suppress=1]

Classifies the given VPLMN against the running config. Returns
`policy=<lbo|trf|home> vplmn=<id> route=<r> anchor=<0|1> mode=<local|external>`.
Pass `suppress=1` to simulate a subscriber with `roaming-allowed=false` (forces `home`).

    mmtel status

The `roaming:` line reports `mode=<local|external> home=<id> default=<policy>
partners=<n> hits=lbo/<n> trf/<n> home/<n>` when `<roaming>` is configured.

### Accepted limitations

- **The AS marks and routes but cannot force VPLMN bearer break-out.** Whether the
  visited network actually performs LBO at the bearer layer is outside SIP AS scope.
- **`home-network-id` is informational only.** No per-call behavior is currently keyed
  off the home PLMN identity.
- **`mode="external"` RAVEL query is a stub.** Wire a live RAVEL/AS HTTP query at the
  external branch of `mm_roam_classify` in `src/mm_roam.c`.

## Lawful Interception — X1 / X2 / X3 (SP10)

Sub-project 10 adds carrier-mandatory Lawful Interception (`mmtel.md` §12.1; TS 33.107 /
TS 33.108) as a **silent, warrant-driven overlay** — invisible to the intercepted
subscriber, with real LIG (LI Gateway) transport left as a `mode="external"` seam.

- **X1 (administration)** — provision/list/revoke interception warrants keyed by target
  IMPU. Warrants are **dynamic runtime state in Redis** (cluster-visible; any node
  intercepts the target regardless of which node the call lands on), **never config** —
  provisioned via the `mmtel li` API.
- **X2 (IRI — Intercept Related Information)** — silently mirror the target's SIP signaling
  events (setup, answer, supplementary-service changes, teardown) as IRI records.
- **X3 (CC — Content of Communication)** — for an `iri+cc` warrant, media-anchor the call
  and replicate the RTP to a sink.

### Configuration (`<lawful-intercept>` block inside `mmtel.conf`)

Only the **delivery/transport** config lives here — **warrants are never in config**.

```xml
<lawful-intercept mode="local">                 <!-- local (sink proof) | external (real LIG, stub) -->
  <param name="iri-sink" value="/opt/mmtel/li/iri"/>   <!-- local-mode X2 sink dir -->
  <param name="cc-sink"  value="/opt/mmtel/li/cc"/>    <!-- local-mode X3 media sink dir -->
  <!-- named delivery endpoints referenced by warrant x2=/x3= (keeps LIG topology out of Redis) -->
  <endpoint name="lig-1" x2="sip:x2@lig.secure.example" x3="sip:x3@lig.secure.example"/>
</lawful-intercept>
```

**Opt-in by presence:** with **no `<lawful-intercept>` block**, the feature is fully inert —
no Redis lookup is even attempted, no `MM_LI` marker, no `li:` status line — byte-identical
to a pre-SP10 deployment.

### Provisioning warrants (X1)

    mmtel li add <impu> liid=<id> scope=iri|iri+cc [x2=<ref> x3=<ref>]
    mmtel li remove <impu>
    mmtel li list admin        -- ADMIN-GATED (see Security below)

`scope=iri` captures signaling only; `scope=iri+cc` additionally forces the media anchor and
forks the RTP. `x2`/`x3` are **references** into the config `<endpoint>` table (topology stays
in config, not in the warrant). Warrants persist until explicitly revoked (no TTL).

### How it works

1. **Silent check** — early in `mmtel_inbound_function` (right after the served IMPU resolve
   and the SP7 emergency classify), `mm_li_check` does one Redis GET on the served IMPU and,
   for termination, the peer/caller IMPU (intercept the target whether calling or called).
   A miss is the common zero-cost path; **Redis-down fails open** (no interception, the call
   is unaffected).
2. **X2 IRI** — on a hit, IRI records are emitted at `setup` / `answer` / `teardown` (via the
   CHANNEL_ANSWER and CHANNEL_HANGUP_COMPLETE binds) and at supplementary-service decision
   points (`cdiv` / `cw` / `barring`). `mode="local"` appends to the IRI sink file;
   `mode="external"` logs a seam marker and falls through to the sink so nothing is lost.
3. **X3 CC** — an `iri+cc` warrant ORs into the SP3 full-media anchor decision and
   `switch_ivr_record_session` forks the media to `<cc-sink>/<liid>-<uuid>.wav`. An `iri`-only
   target stays on the bypass fast path.

### No-alerting (silence by construction)

Interception adds **no** SIP header toward the target, no announcement, no charging change, no
`verstat`/`Privacy` change. LI state rides a single internal channel var (`mmtel_li_liid`, no
`sip_h_` prefix — never reaches the wire) plus call-local C state; all `MM_LI` markers are
`DEBUG`-level, and target identities are never logged. The **only** observable difference for a
`cc` target is that the call is media-anchored (an operational reality of X3).

### Log markers (all DEBUG)

- `MM_LI iri liid=<id> event=<setup|answer|teardown|supp-service:cdiv|cw|barring>` — an IRI record.
- `MM_LI cc liid=<id> sink=<path>` — X3 media fork attached.
- `MM_LI x2 mode=external not-configured` / `MM_LI x3 mode=external not-configured` — seam stub fires.

### Status

    mmtel status

The `li:` line reports `mode=<local|external> warrants=<n> hits=iri/<n> cc/<n>` when
`<lawful-intercept>` is configured — **counts only, never identities**.

### Security

LI is the highest-sensitivity subsystem — the security posture is the feature:

- **Warrant store is access-gated.** `mmtel li list` is refused without the explicit `admin`
  argument. This in-module keyword is a documented marker: **real access control is an ACL on
  the FreeSWITCH event-socket / API in production** (an in-module command carries no caller
  identity to authorize). ACL the `mmtel:li:` Redis key-space separately from the rest of `mmtel:*`.
- **No tipping-off, by construction** (see No-alerting above).
- **Topology hiding.** Warrants carry endpoint *references*, not LIG addresses; the address
  table is config-only. A Redis compromise yields target identities (ACL-protected) but not the
  delivery topology.
- **Fail-open on infrastructure, fail-closed on authorisation.** Redis down ⇒ no interception
  that call (never break service); a warrant that *is* read is always honoured.

### Accepted limitations

- **Real X1/X2/X3 wire transport is a seam.** SP10 proves the interception logic against local
  sinks; the ETSI TS 102 232 / 3GPP TS 33.108 encodings and IPsec tunnel are the `mode="external"`
  integration job (deferred). Endpoint ref→address resolution against the config `<endpoint>`
  table lands with that transport — in `mode="local"` no LIG address is materialised anywhere.
- **X3 forces the anchor.** A `cc` target's calls always take the full-media anchored path and
  pay its media cost — unavoidable for content replication on a bypass-media AS.
- **Delivery is best-effort.** A failed IRI/CC write is logged for the operator but never
  degrades or drops the target's call (silence outranks delivery guarantees at the AS layer).
- **Node-local anchor.** A `cc` intercept survives only on the node carrying the anchored call
  (SP12 scope).

## IM-SSF — legacy IN / CAMEL event hook (SP11)

Sub-project 11 adds the IM-SSF (IP Multimedia Service Switching Function) event hook
(`mmtel.md` §15) — a thin, **notification-only** overlay that lets an operator keep a legacy
CAMEL/INAP IN platform in the loop while running VoLTE on mod_mmtel. At IN-relevant points of a
call, mod_mmtel fires a FreeSWITCH custom event (`mmtel::imssf`); a **separate SIGTRAN sidecar**
consumes the stream and translates it to MAP/CAP/INAP over SIGTRAN. **No SS7 stack is linked in
the module** — it only produces events (the §15 "keep it out of the module" mandate).

- **Four Trigger-Detection-Points** — `setup` (CAMEL DP2 analogue, pre-route), `answer` (DP7),
  `disconnect` (DP9), and `ss` (supplementary-service invocation at CDIV / CW / barring / ECT).
- **Config-driven arming** — only the DPs the legacy platform needs are armed; a DP not listed
  does not fire (bounds event volume to what the sidecar consumes).
- **Per-subscriber gate** — optional `require-subscription` fires only for subscribers whose
  profile carries an active `camel-subscription-info`, passing the opaque `service-key` through
  to the sidecar so it can route to the right SCP logic.

### Configuration (`<im-ssf>` block inside `mmtel.conf`)

```xml
<im-ssf enabled="true">
  <!-- arm only the DPs the legacy platform needs; an absent DP does not fire -->
  <trigger dp="setup"/>
  <trigger dp="answer"/>
  <trigger dp="disconnect"/>
  <trigger dp="ss"/>
  <param name="require-subscription" value="true"/>   <!-- true = fire only for subscribers whose
                                                            profile carries camel-subscription-info -->
</im-ssf>
```

**Opt-in by presence:** with **no `<im-ssf>` block**, the feature is fully inert — no event, no
`MM_IMSSF` marker, no `imssf:` status line — byte-identical to a pre-SP11 deployment.

### Per-subscriber CAMEL arming (simservs profile)

```xml
<camel-subscription-info active="true">
  <service-key>101</service-key>          <!-- opaque; passed through verbatim in the event -->
</camel-subscription-info>
```

When `require-subscription="true"`, only subscribers with an active `camel-subscription-info` emit
events; the `service-key` rides the `imssf-service-key` header for the sidecar to route to the
right SCP. Absent element + `require-subscription="true"` ⇒ no events for that subscriber.

### The `mmtel::imssf` event

Each armed DP fires a custom event carrying: `imssf-dp` (`setup|answer|disconnect|ss`),
`imssf-served-impu`, `imssf-caller`, `imssf-callee`, `imssf-category`, `imssf-direction`
(`orig|term`), `imssf-ro-session-id` (Ro charging-correlation id — present from `answer` onward,
empty at `setup` since CCR-I has not yet fired), `imssf-service-key`, `imssf-detail`
(e.g. the SS decision point), and `imssf-timestamp`. A sidecar binds the event with
`switch_event_bind` on `mmtel::imssf` or an ESL subscription — the same trust boundary
FreeSWITCH already applies to CDR/CHANNEL events.

### Debug API + status

    mmtel imssf test <impu> [dp=setup|answer|disconnect|ss]

Builds and fires one `mmtel::imssf` event against the running config (honouring the arming gate;
subscription treated as satisfied) and prints what would be emitted — without placing a call. The
test path fires and logs the marker but does **not** bump the operator counters.

    mmtel status

The `imssf:` line reports `enabled=<on|off> armed=setup/<0|1>,answer/…,disconnect/…,ss/… ` plus
`require-subscription=<on|off>` and a per-DP `hits=s/<n>,a/<n>,d/<n>,ss/<n>` fired-event counter
when `<im-ssf>` is configured.

### Log markers

- `MM_IMSSF dp=<setup|answer|disconnect|ss> served=<impu> ro-session-id=<id|-> detail=<...>` —
  a fired event (NOTICE).
- `MM_IMSSF event fire failed dp=<...>` / `event create failed dp=<...>` — best-effort emit
  failure (DEBUG); the call is never affected.

### Accepted limitations

- **Notification, not control.** SP11 emits events; it does not await an SCP decision to gate
  call progress. Synchronous CAMEL prepaid control (Apply-Charging / Release from the SCP) needs
  a request/response INAP path and is out of scope — Ro online charging (SP1) covers real-time
  credit control in the modern stack.
- **Sidecar owns SS7.** All MAP/CAP/INAP/TCAP/SIGTRAN encoding and connectivity live in the
  separate consumer process. mod_mmtel neither links nor tests an SS7 stack.
- **At-least-once, best-effort delivery.** Events ride the FreeSWITCH event bus; a sidecar that
  is down misses events (the bus does not persist them). Guaranteed delivery / replay is a
  sidecar concern (durable subscription), not the module's.
- **No feedback path.** The hook is fire-and-forget, so a malicious or compromised sidecar cannot
  influence call routing through it — a deliberate safety property of the notification-only design.

## HA clustering + DR (SP12)

The Redis state store can run as a single endpoint (default, SP1) or as a Redis
Cluster with cross-DC disaster-recovery failover. Enable via an `<ha>` block in
`mmtel.conf`, inserted before `<settings>`:

    <ha redis-cluster="true" failover-threshold="2" failback-probe-secs="5">
      <primary>
        <node host="10.0.0.1" port="7000"/>
        <node host="10.0.0.2" port="7000"/>
        <node host="10.0.0.3" port="7000"/>
      </primary>
      <dr>
        <node host="10.1.0.1" port="7000"/>
        <node host="10.1.0.2" port="7000"/>
        <node host="10.1.0.3" port="7000"/>
      </dr>
    </ha>

- `redis-cluster="false"` or no `<ha>` block → single-endpoint path, byte-identical
  to SP1.
- `<dr>` omitted → HA-only (cluster client, no DR side to fail over to).
- Nodes are seeds; the full slot topology is discovered from `CLUSTER SLOTS`.
- `failover-threshold` = consecutive hard primary failures before switching to DR.
- `failback-probe-secs` = re-probe cadence for a downed primary (also forced by
  `mmtel ha probe`).

**Behaviour:** on `failover-threshold` consecutive primary failures the client
rebuilds its slot map from the `<dr>` seeds and serves DR (`MM_HA failover` logged,
`active-dc=dr` in `mmtel status`). `mmtel ha probe` fails back to primary once it
answers (`MM_HA failback`). With both clusters down, ops fail open exactly like the
SP1 "redis down" path and calls still complete on the degraded/UDR path. Cross-DC
data consistency relies on ops-configured Redis replication between the clusters.

**Status line:**

    ha: cluster=on active-dc=primary nodes-reachable=3 slot-coverage=16384/16384 failovers=0

**Accepted limitation:** in-flight anchored calls (node-local dialog/media state)
drop on a hard node/DC failover — persistent state survives via Redis, but there is
no mid-call dialog reconstruction.

## Project

[Changelog](CHANGELOG.md) · [Contributing](CONTRIBUTING.md) · [Security policy](SECURITY.md)

Licensed under GPL-3.0-or-later, see [LICENSE](LICENSE). Copyright (C) 2026 Protocol Hermit.
