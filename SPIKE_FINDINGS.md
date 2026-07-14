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

