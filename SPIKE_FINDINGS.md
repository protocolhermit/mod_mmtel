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

Not yet run. NOTE the S1 lesson: mid-dialog/response interception fights the
bypass-media signal-bridge. If S2 shows the transferor's REFER cannot be
caught by a module event bind (or driven via `uuid_*`) on a signal-bridged
leg, ECT is deferred the same way — do not ship a partial transfer.

## S3 — AoC tariff AVP exposure

Not yet run.
