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
