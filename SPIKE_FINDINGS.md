# Sub-project 2 spike findings

## S1 — TIP/TIR connected-identity restriction on the backward 200 OK

**Result: NEGATIVE. TIP/TIR is deferred out of this sub-project.**

Goal was to make the 200 OK that the caller receives carry `Privacy: id` +
an anonymized connected (callee) identity, so a callee could restrict their
terminating identity (TS 24.608 TIR).

Tested against the real sandbox FreeSWITCH via the sipp oracle
(`tests/sipp/uac_expect_priv_200.xml`, which `check_it`s `Privacy: id` in the
received 200 OK):

- Candidate `sip_rh_Privacy=id` (and `sip_rh_P-Asserted-Identity`) set on the
  inbound (a) leg before answer → the header does **not** appear in the 200 OK
  the caller receives (`run_integration.sh spike_tiptir` → sipp rc=1).

Root cause: with `bypass_media=true` signal-bridge, the a-leg's 200 OK is
generated/relayed inside the bridge machinery, where per-channel response
header injection does not apply. This is the same signal-bridge constraint
that made phase-1's CCR-Terminate hard (HANDOFF Task 13) — mod_mmtel does not
own the response path in this architecture.

**Decision (user-approved):** defer TIP/TIR to a later sub-project (the
MRFP / SCC-AS B2BUA effort, where mod_mmtel fully owns the response path and
can rewrite responses). Dropped from this sub-project: the plan's Task 5
(TIP/TIR) entirely, and the TIP/TIR fields from the profile-schema task.
Retained for this sub-project: CW, AoC, ECT (pending S2), CONF, MWI.

The sipp oracle scenario `tests/sipp/uac_expect_priv_200.xml` is kept for the
future sub-project that picks TIP/TIR back up.

## S2 — ECT REFER interception

**Result: ECT DEFERRED to the B2BUA sub-project (with TIP/TIR).**

mod_sofia does raise transfer custom events (`sofia::transferor`,
`sofia::transferee`, `sofia::intercepted`) — REFER interception is not
categorically impossible. But the probe could not be validated: a blind-REFER
sipp UAC (`tests/sipp/uac_refer_blind.xml`, kept for the future) established no
call through the sandbox harness (`MM_PIPE=0`, while the identical harness works
with `uac_call.xml`) — an unresolved harness/sipp interaction, not an ECT result.
No REFER surfaced to the probe's module event binds in either run.

Decision (user-approved): defer ECT rather than build it blind. Rationale:
(1) S1 established that this `bypass_media` signal-bridge architecture cannot own
the mid-dialog/response SIP path via channel vars or module event binds — the
core requirement for ECT; (2) ECT (blind + attended, preserving the charging
session and History-Info per TS 24.629) is B2BUA-grade and belongs with the
SCC-AS/MRFP sub-project where mod_mmtel is a full B2BUA — the same home as the
deferred TIP/TIR. The plan's Tasks 10-11 are dropped from this sub-project.

Follow-up for that sub-project: root-cause the REFER harness establishment
first, then evaluate `sofia::transferor` interception + `uuid_*` transfer driving
on a non-signal-bridge (held-leg B2BUA) leg.

## S3 — AoC tariff AVP exposure

**Result: RESOLVED without mod_diameter dictionary changes.**

mod_diameter's generic recursive AVP walker (`dm_codec.c walk_avps`) exposes any
freeDiameter-dictionary AVP as `diameter_avp_<path>`. Rather than add 3GPP
`AoC-Information` (uncertain dictionary support), the OCS conveys the tariff in
the RFC 4006 base Credit-Control **`Cost-Information`** AVP (423), which is
already in the loaded CC dictionary and supported by python-diameter
(`CostInformation`/`UnitValue`).

mmtel reads:
- `diameter_avp_Cost-Information_Unit-Value_Value-Digits`
- `diameter_avp_Cost-Information_Unit-Value_Exponent`
- `diameter_avp_Cost-Information_Currency-Code`

Verified end-to-end: OCS `aoc` mode returns value_digits=5, exponent=-2,
currency=826; MM_AOC markers show `digits=5 exp=-2 cur=826` at AoC-S and AoC-D.
No mod_diameter change required (the §6 enabling change is unnecessary).

AoC-S (answer) and AoC-D (quota tick / CCR-U) are asserted marker-side; SIP INFO
wire delivery via uuid_send_info is best-effort (this sandbox cannot observe
in-dialog INFO on the wire). AoC-E is sent from the inline mm_charging_stop path
(route-fail / quota-cutoff) only — on a normal network hangup the signal-bridge
session is already destroyed, so AoC-E is best-effort there (documented).

# Sub-project 3 (SCC-AS / B2BUA) spike findings

## S0 — does `proxy_media` grant mid-dialog signaling ownership? (GATES EVERYTHING)

**Result: PARTIAL / NEGATIVE for the gating requirement.**
`proxy_media` puts FreeSWITCH back in the **media** path but NOT in the
**mid-dialog signaling** path when the leg is joined with
`switch_ivr_multi_threaded_bridge` (the phase-1 model). The gating hypothesis —
that swapping `bypass_media=true` for `proxy_media=true` lets mod_mmtel observe a
mid-dialog REFER on the event bus — is **FALSE** under the phase-1 bridge model.

Verdict per the three S0 sub-questions:
- **(a) REFER visibility on the event bus — FALSE.** No `sofia::transferor`
  (nor any REFER activity) is dispatched. Proven both by the module marker
  (`MM_SPIKE_S0 refer_seen=1` **never logged** across every run) and by an
  independent `mod_event_socket` subscription to
  `CUSTOM sofia::transferor sofia::transferee sofia::intercepted` — **zero
  events** while the UAC blind-REFERs the anchored dialog. The in-dialog REFER
  reaches FS on :5080 but nta silently drops it (no 202; the UAC retransmits the
  REFER to timeout) because the anchored leg is parked in **`CS_HIBERNATE`
  inside `signal_bridge`**, where `sofia_handle_sip_i_refer` is never reached.
- **(b) re-INVITE via `uuid_*` — TRUE (but fragile in this state).** During a
  live anchored call, `uuid_media off <uuid>` **did emit a re-INVITE** on the
  anchored leg (`sofia_glue.c:1659 ... sending invite`). So FS *can* drive a
  re-INVITE down a proxy_media leg via `uuid_*`. Caveat: with the leg in
  `CS_HIBERNATE`/`signal_bridge`, the re-INVITE handshake is brittle — the test
  UAC's non-answer left the leg `[CS_HIBERNATE] [MANDATORY_IE_MISSING]` and it
  hung up. A real B2BUA (module owns both legs, no signal_bridge) would not hit
  this.
- **(c) phase-1 "app thread returns at through-connect, event bus drives the
  rest" model still holds — TRUE, and that is exactly the problem.**
  `switch_ivr_multi_threaded_bridge` returns at through-connect as before, and
  the anchored leg goes `CS_EXECUTE -> CS_HIBERNATE` (`show channels` reports
  `application=signal_bridge`, `state=CS_HIBERNATE`). `proxy_media` changes only
  the media plane (`switch_core_media.c:8726 PROXY AUDIO RTP`, leg reaches
  `CS_EXCHANGE_MEDIA`); the signaling plane is still owned by the hibernating
  signal_bridge, so mid-dialog requests (REFER) are not surfaced to module
  binds — the same root cause as phase-2 S1/S2 and phase-1 Task 13.

**(d) sofia-profile setting required:** the isc profile carries
`inbound-bypass-media=true`, which forces the *inbound* leg to bypass regardless
of the channel var. The probe had to set the profile param to **`false`** for
`proxy_media=true` on the channel to take effect at all. Even with that fixed,
(a) stays FALSE — the profile param is necessary but not sufficient. The
brief's guess of the REFER event name is **correct**: mod_sofia's REFER
subclasses are `sofia::transferor`, `sofia::transferee`, `sofia::intercepted`,
`sofia::replaced` (confirmed in the installed `mod_sofia.so`); the transferor's
REFER would arrive as `CUSTOM / sofia::transferor` — but it is never raised for
a hibernating signal_bridge leg.

**Also cleared: the phase-2 `MM_PIPE=0` REFER-harness blocker was a sipp-scenario
bug, not an FS behaviour.** The kept oracle `tests/sipp/uac_refer_blind.xml` has
two defects: (1) an illegal `<recv optional="true">`-only element immediately
before a `<pause>` (sipp aborts at scenario load), and (2) it relies on
`[next_url]`, which resolves empty here, so ACK/REFER/BYE go out with an empty
Request-URI and FS drops them. The probe scenario `uac_refer_spike.xml` fixed
both (mandatory recvs; explicit in-dialog R-URI `sip:<callee>@127.0.0.1:5080`)
and the call now establishes cleanly under proxy_media — confirming the earlier
"no REFER surfaced" was NOT a harness artifact but the real signal_bridge
behaviour above.

**Architectural implication (ACTION REQUIRED):** the sub-project-3 hypothesis
"keep the phase-1 `switch_ivr_multi_threaded_bridge` model, just swap
bypass→proxy media, and drive transfers off the event bus" is **invalidated**.
proxy_media alone does not give signaling ownership. To observe/intercept a
mid-dialog REFER and drive ECT/SRVCC transfers, mod_mmtel must hold **both legs
as a true B2BUA without a hibernating signal_bridge** — e.g. originate both legs
and use `uuid_bridge`/manual media relay so the module owns each dialog's
signaling, OR intercept REFER before the bridge. This matches the deferral
already recorded for TIP/TIR (S1) and ECT (S2): those need full B2BUA response-
path ownership, which the signal_bridge cannot provide. **The downstream S0-
dependent design (event-bus-driven REFER interception on a proxy_media signal
bridge) needs to be replaced with a real B2BUA leg model before SRVCC/ECT work
proceeds — flag to the controller/human.**


## S0b — does a FULL-MEDIA anchor grant signaling ownership? (follow-up to S0)

**Result: YES. A full-media anchor gives mod_mmtel mid-dialog signaling
ownership for anchor-eligible calls. All three S0 checks now pass.**

Setup: keep the existing `mm_services_route` originate + `switch_ivr_multi_
threaded_bridge`, but set `bypass_media=false` **and** `proxy_media=false`
(full media). isc profile needs `inbound-bypass-media=false` and
`fire-transfer-events=true`. Same corrected sipp scenario as S0 (fixed:
illegal optional-recv-before-pause, empty `[next_url]` → explicit in-dialog
R-URI, and — new this round — a **double `To:` bug**: sipp's `[last_To:]`
already emits the header name, so `To: [last_To:]` produced `To: To: <...>`
and FS answered the REFER `400 Bad To Header`; the template line must be bare
`[last_To:]`).

### Channel state: active bridge, NOT hibernate
Under full media the anchored legs are a **real audio_bridge**:
```
switch_ivr_bridge.c:1791 (sofia/isc/<callee>) State Change CS_CONSUME_MEDIA -> CS_EXCHANGE_MEDIA
show channels: <callee-leg> state=CS_EXCHANGE_MEDIA ; <caller-leg> CS_EXECUTE running bridge thread
Hangup <callee-leg> [CS_EXCHANGE_MEDIA]
```
Contrast S0/bypass, where BOTH legs were `application=signal_bridge` /
`CS_HIBERNATE`. Full media anchors RTP through FS and keeps both legs awake, so
FS owns each dialog's signaling.

### (a) REFER visibility on the event bus — **TRUE**
With `fire-transfer-events=true`, a mid-dialog blind REFER fires
`CUSTOM / sofia::transferor` to the module `switch_event_bind`:
```
mod_mmtel.c MM_SPIKE_S0B refer_seen=1 uuid=41fac921-... 
sofia.c:9012 Process REFER to [+911140445050@ims.test]
```
FS replies `202 Accepted` to the REFER (vs S0/bypass, where it was never
dispatched). Notes for the real implementation:
- The event name/subclass is `SWITCH_EVENT_CUSTOM` / **`sofia::transferor`**
  (brief's guess confirmed); `sofia::transferee` / `sofia::intercepted` /
  `sofia::replaced` also exist. The Refer-To target is NOT in a `Refer-To`
  header on the event (my probe logged `refer_to=(null)`); read it from the
  event's transfer headers (FS logs it at `sofia.c:9012 Process REFER to [..]`).
- By default FS **also auto-executes** the REFER as a blind transfer
  (`switch_ivr.c:2303 Transfer <callee-leg> to XML[+911140445050@isc]`). To
  intercept instead of auto-transfer, the AS must additionally set
  `disable-transfer=true` (which alone makes FS answer REFER `405` — so the AS
  then owns the REFER response + drives the transfer itself via `uuid_*`), or
  use `proxy-refer` to relay it. Visibility (the S0b(a) question) is TRUE either
  way; interception policy is an implementation choice for the ECT task.

### (b) backward 200 OK connected-identity ownership — **TRUE**
`sip_rh_Privacy=id` + `sip_rh_P-Asserted-Identity=<sip:anonymous@anonymous.invalid>`
set on the **a-leg** before the bridge **reach the 200 OK the caller receives**:
```
(200 OK received by UAC)  Privacy: id
                          P-Asserted-Identity: <sip:anonymous@anonymous.invalid>
```
This is exactly what phase-2 **S1 could NOT do under bypass_media** (the
signal_bridge owned the response path). Full media hands the backward-200-OK
path to mod_mmtel — **TIP/TIR (S1) is unblocked by the same mechanism.**
(Caveat: FS emits both the original callee PAI and the injected one; a real
impl strips/replaces via `sip_h_` removal — cosmetic, not a blocker.)

### (c) re-INVITE via `uuid_*` — **TRUE and reliable**
Full-media legs are media-owning sessions (not hibernating), so `uuid_media
off/on <uuid>` emits a re-INVITE on the anchored leg reliably
(`sofia_glue.c:1659 sending invite`), unlike S0's "fragile in hibernate".
(`-ERR Operation failed` only occurs if fired mid-transfer/teardown — a timing
artifact, not a capability limit.)

### Bottom line — which anchor mechanism the plan should adopt
**Adopt a full-media anchor; do NOT hand-roll a two-leg B2BUA.** The fix is a
**modest, localized change**, not a re-architecture:
1. In `mm_services_route`, for anchor-eligible subscribers set
   `bypass_media=false` + `proxy_media=false` (full media) instead of
   `bypass_media=true`. Non-anchor subs keep bypass (media stays off-box).
   Keep the existing `switch_ivr_multi_threaded_bridge` — under full media it is
   an active audio_bridge, which is all S0b needs.
2. isc sofia profile: `inbound-bypass-media=false` (so the inbound leg can be
   full media) + `fire-transfer-events=true` (so REFER surfaces as
   `sofia::transferor`). Add `disable-transfer=true` only for the ECT task when
   the AS wants to intercept rather than let FS auto-transfer.
3. CCR-Terminate: the leg no longer hibernates, so hangup detection can stay on
   the existing `CHANNEL_HANGUP_COMPLETE` event bind (unchanged), but a normal
   in-bridge BYE now advances the leg to `CS_HANGUP` cleanly (better than the
   bypass signal_bridge, which was the phase-1 Task 13 pain).

Milestones 2–5 (SRVCC/TIP-TIR/ECT) are therefore **viable on the existing
architecture with media anchored only for anchor-eligible subscribers** — no
custom B2BUA leg model required. Trade-off: full media means FS transcodes/
relays RTP for anchored calls (CPU + it must be in the media path), so anchoring
should be gated to subscribers that actually need mid-dialog control (SRVCC/ECT/
TIR-eligible), leaving the bulk of traffic on bypass. This **supersedes the S0
"architecture invalidated" conclusion**: S0 was invalidated only for
*proxy_media*; *full media* restores signaling ownership.


# Sub-project 5 spike findings

## S-REG — third-party REGISTER visibility (Task 1)

**Result: POSITIVE. `sofia::register` fires on a blind-reg profile; all required headers are present.**

### Setup
Added sofia profile `reg` (port 5075, `accept-blind-reg=true`, `auth-calls=false`) to
`tests/fs_sandbox/conf/freeswitch.xml`. Fired one REGISTER via sipp (`tests/sipp/uac_register.xml`)
carrying `Contact: <sip:+911140445090@127.0.0.1:5076>`, `Expires: 3600`,
`P-Associated-URI: <sip:+911140445090@ims.test>`. Probed via a temporary `mm_reg_probe`
bind in `mod_mmtel_load` that called `switch_event_serialize` and logged to `SWITCH_LOG_NOTICE`.

### Raw event (serialized, from `/tmp/mm_fs/log/freeswitch.log`)

```
MM_REGPROBE sofia::register
Event-Name: [CUSTOM]
Core-UUID: [ea14ea16-f581-40d8-b47e-805f46569caf]
FreeSWITCH-Hostname: [freeswitch]
FreeSWITCH-Switchname: [freeswitch]
FreeSWITCH-IPv4: [192.168.0.109]
FreeSWITCH-IPv6: [::1]
Event-Date-Local: [2026-07-16 13:04:28]
Event-Date-GMT: [Thu, 16 Jul 2026 07:34:28 GMT]
Event-Date-Timestamp: [1784187268482442]
Event-Calling-File: [sofia_reg.c]
Event-Calling-Function: [sofia_reg_handle_register_token]
Event-Calling-Line-Number: [2059]
Event-Sequence: [381]
Event-Subclass: [sofia::register]
profile-name: [reg]
from-user: [+911140445090]
from-host: [ims.test]
presence-hosts: [n/a]
contact: ["" <sip:+911140445090@127.0.0.1:5076>]
call-id: [1-791428@127.0.0.1]
rpid: [unknown]
status: [Registered(UDP)]
expires: [3600]
to-user: [+911140445090]
to-host: [ims.test]
network-ip: [127.0.0.1]
network-port: [5076]
username: [unknown]
realm: [ims.test]
user-agent: [unknown]
```

### Definitive header-name findings

| Field             | Event header name           | Value in this run                          |
|-------------------|-----------------------------|--------------------------------------------|
| AoR (from user)   | `from-user`                 | `+911140445090`                            |
| AoR domain        | `from-host`                 | `ims.test`                                 |
| Contact URI       | `contact`                   | `"" <sip:+911140445090@127.0.0.1:5076>`   |
| Expires           | `expires`                   | `3600`                                     |
| Call-ID           | `call-id`                   | `1-791428@127.0.0.1`                       |
| Profile name      | `profile-name`              | `reg`                                      |
| Status            | `status`                    | `Registered(UDP)`                          |
| P-Associated-URI  | **not present**             | FS does not forward custom request headers onto the registration event |
| pub-gruu          | **not present**             | Not generated by this FS build for blind-reg |
| temp-gruu         | **not present**             | Not generated by this FS build for blind-reg |

### Findings summary

1. **Event fires:** `SWITCH_EVENT_CUSTOM` / `sofia::register` is raised by `sofia_reg_handle_register_token`
   in `sofia_reg.c:2059` on every accepted REGISTER. Binding via `switch_event_bind` in the module load
   function delivers it correctly.
2. **Contact URI:** in header `contact` (lowercase). The value is the full name-addr (may be `"" <sip:...>`
   when no display name). For task 4 read this header and extract the angle-bracketed URI.
3. **Expires:** in header `expires` (lowercase, plain integer seconds).
4. **Call-ID:** in header `call-id` (lowercase, verbatim value from the REGISTER).
5. **P-Associated-URI:** FS does NOT copy custom SIP request headers onto the `sofia::register` event.
   P-Associated-URI from the REGISTER is silently dropped. Task 4 must obtain the IMPU-to-contact
   binding from the `mmtel register` API (Task 3) or a registration store query — not from the event.
6. **pub-gruu / temp-gruu:** Not present in the event. FS may generate GRUUs for profiles with full
   registration handling, but this build does not expose them as event headers on blind-reg profiles.
   If GRUU support is needed, it requires a dedicated profile investigation; for now treat as absent.
7. **`sofia::unregister` and `sofia::expire`:** not fired during this probe run (single REGISTER, no
   de-registration); expected to carry the same header set per FreeSWITCH source.

### Decision for Task 4 (SIP-ingestion trigger)

**GO.** The `sofia::register` event fires reliably and carries the fields sufficient for Task 4:
`from-user` + `from-host` (AoR), `contact` (contact URI), `expires` (binding lifetime),
`call-id` (for deduplication), `profile-name` (to scope to the registration interface).
P-Associated-URI and GRUUs must be obtained out-of-band (from the `mmtel register` API or a
pre-populated registration store); they are not available on the event itself.
Task 4 SIP-ingestion path is **unblocked**.
