# HSS Sh-Interface UDA — MMTEL Repository Data (simservs) XML Reference

## 0. Scope & terminology

This document specifies the XML body that the HSS returns to `mod_mmtel` in the
Diameter **Sh User-Data-Answer (UDA)**, `User-Data` AVP (703/606-family, `Data-Reference
= 0 RepositoryData`), for the MMTEL Application Server (AS) transparent data set.
The prompt that requested this doc calls that payload the "MMTEL ATS" — there is
no `ATS` acronym anywhere in this codebase or in 3GPP TS 24.6xx/29.328/29.364;
it is read here as **"AS Transparent data Set"**, i.e. exactly the subscriber
`<simservs>` document HSS hands to the MMTEL AS. If a different meaning was
intended, flag it and this doc can be re-scoped.

Ground truth used below:

- Parser: [`src/mm_profile.c`](../src/mm_profile.c) / [`src/mm_profile.h`](../src/mm_profile.h)
- Fetch path: `mm_profile_get()` → `diameter_request app=Sh command=UDR` (via `mod_diameter`) → `diameter_avp_User-Data` → `mm_profile_parse()`
- Design intent, stated explicitly in the spec doc: *"pragmatic subset of 3GPP simservs (TS 29.364 / TS 24.623), served verbatim by the test HSS peer"* — [`docs/superpowers/specs/2026-07-12-mod-mmtel-phase1-design.md:371`](superpowers/specs/2026-07-12-mod-mmtel-phase1-design.md)
- Feature-to-spec map: [`docs/FEATURES.md` §3.4–3.21](FEATURES.md)

## 1. Envelope gap (read this before the schema below)

3GPP TS 29.328/29.329 define the Sh `User-Data` AVP as an XML instance rooted at
`<Sh-Data>`, wrapping the actual service payload inside `<RepositoryData>`:

```xml
<Sh-Data>
  <RepositoryData>
    <ServiceIndication>mmtel</ServiceIndication>
    <SequenceNumber>1</SequenceNumber>
    <ServiceData>
      <!-- the simservs document goes here, per TS 29.364 -->
    </ServiceData>
  </RepositoryData>
</Sh-Data>
```

`mod_diameter`'s own generic Sh test peer produces exactly this envelope
(`<Sh-Data><RepositoryData><ServiceIndication>mmtel</ServiceIndication>…`, see
`mod_diameter/tests/peer/test_peer.py`). **`mod_mmtel` does not.** `mm_profile_parse()`
(`mm_profile.c:94`) calls `switch_xml_parse_str_dynamic()` on the raw AVP value and
then does `switch_xml_child(root, "call-source")` etc. directly off the parsed
root — i.e. it requires the `User-Data` AVP content to **be** the `<simservs>`
document itself, with no `<Sh-Data>/<RepositoryData>/<ServiceData>` wrapper. The
project's own test HSS (`tests/peer/mmtel_peer.py:141`) matches this by returning
raw `<simservs>…</simservs>` as `user_data`, not the TS 29.328 envelope.

**Status: implemented.** `mm_profile_parse()` (`mm_profile.c`) performs a
namespace-tolerant, depth-first search for a node named `simservs` anywhere
under the parsed `User-Data` root before reading any service element. This
means the literal TS 29.328 envelope shown above, a bare `<simservs>`
document (what the project's own test HSS peer sends), and a
namespace-prefixed variant (e.g. `<shd:Sh-Data>...<shd:simservs>`) all
resolve to the same parsed profile — no HSS-side patching and no module
configuration is required. See
`docs/superpowers/specs/2026-08-15-hss-uda-envelope-flexibility-design.md`
for the design and `scenario_profile_envelope` in
`tests/run_integration.sh` for the integration coverage.

If a document genuinely has no `simservs` element anywhere (malformed input,
or a payload for something other than the MMTEL repository data), parsing
falls back to treating the raw root as the body, which — as before — means
every service lookup misses and the module proceeds with an empty profile
(`found = 1`, no services active) rather than failing the call.

## 2. The `<simservs>` body as currently implemented

This is what a `UDR` for `Data-Reference=0` should return today, annotated:

```xml
<simservs>

  <!-- VENDOR ADDITION — not part of any 3GPP simservs schema. Used before profile
       parsing even completes, purely for mod_mmtel's own number-analysis engine.
       mm_profile.c:98 -->
  <call-source>csDelhi</call-source>

  <!-- OIR — TS 24.607. Implemented as a boolean via "active" only; the
       <default-behaviour> child that the real TS 24.607/24.623 schema defines
       (presentation-restricted | not-restricted) is NOT read. mm_profile.c:101-104 -->
  <originating-identity-presentation-restriction active="true">
    <default-behaviour>presentation-restricted</default-behaviour>  <!-- accepted but ignored -->
  </originating-identity-presentation-restriction>

  <!-- CDIV — TS 24.604. Simplified: no <ruleset>/<cp:conditions>/<actions><forward-to>
       wrapper from the real common-policy-based XCAP schema; flat <rule><conditions/><target/>.
       mm_profile.c:105-128 -->
  <communication-diversion active="true">
    <rule id="cfu">   <conditions/>                          <target>sip:vm@ims.example</target> </rule>
    <rule id="cfb">   <conditions><busy/></conditions>        <target>sip:vm@ims.example</target> </rule>
    <rule id="cfnr">  <conditions><no-answer/></conditions>   <target>sip:vm@ims.example</target>
                      <no-reply-timer>15</no-reply-timer> </rule>
    <rule id="cfnrc"> <conditions><not-reachable/></conditions><target>sip:vm@ims.example</target> </rule>
  </communication-diversion>

  <!-- ICB — TS 24.611. ACR (anonymous-call rejection) is folded in as a rule
       condition (<anonymous/>) rather than the dedicated top-level
       <anonymous-communication-rejection> element TS 24.611/24.623 actually define.
       mm_profile.c:129-133, 75-87 -->
  <incoming-communication-barring active="true">
    <rule><conditions><anonymous/></conditions></rule>
    <rule><conditions><match>\+44207.*</match></conditions></rule>
    <rule><conditions><category>international</category></conditions></rule>
  </incoming-communication-barring>

  <!-- OCB — TS 24.611. mm_profile.c:134-138 -->
  <outgoing-communication-barring active="true">
    <rule><conditions><match>\+880.*</match></conditions></rule>
    <rule><conditions><category>international</category></conditions></rule>
  </outgoing-communication-barring>

  <!-- CW — TS 24.615. Boolean only, no per-media/per-line variants. mm_profile.c:139-142 -->
  <communication-waiting active="true"/>

  <!-- VENDOR ADDITION — inverse-logic roaming policy override, not a 3GPP
       simservs element (roaming architecture per TS 23.401/24.229 is a network
       decision, not subscriber-provisioned simservs). Absent = roaming allowed;
       present + active="false" forces home-routing. mm_profile.c:143-145 -->
  <roaming-allowed active="false"/>

  <!-- AoC — TS 24.647. Real schema element/value names differ (this is a
       vendor-simplified <advice-of-charge><type> pair); still spec-numbered
       correctly. mm_profile.c:146-151 -->
  <advice-of-charge active="true">
    <type>all</type>  <!-- aoc-s | aoc-d | aoc-e | all -->
  </advice-of-charge>

  <!-- VENDOR ADDITION — SRVCC eligibility is not a subscriber-side simservs
       toggle in 3GPP (it's SCC-AS/IFC subscription, TS 23.237); modelled here
       as a simple flag for the anchor gate. mm_profile.c:152-153 -->
  <srvcc active="true"/>

  <!-- TIR — TS 24.608. Boolean only, same <default-behaviour> gap as OIR. mm_profile.c:154-155 -->
  <terminating-identity-presentation-restriction active="true"/>

  <!-- TIP — TS 24.608. mm_profile.c:156-157 -->
  <terminating-identity-presentation active="true"/>

  <!-- ECT — TS 24.629. Boolean permission only ("may this subscriber transfer"),
       no distinction between blind/attended or transferee-side permission
       flags the fuller schema allows. mm_profile.c:158-159 -->
  <explicit-communication-transfer active="true"/>

  <!-- VENDOR ADDITION — personalized ringback tone; not a standard MMTEL
       simservs element name (closest 3GPP concept, customized-alerting-tone,
       TS 24.182, is structured differently and unimplemented — see §4).
       mm_profile.c:160-165 -->
  <personal-ringback active="true">
    <media-code>tone_stream://%(2000,4000,440,480)</media-code>
  </personal-ringback>

  <!-- VENDOR ADDITION — AS-generated network ringback / local body tone, no
       3GPP simservs equivalent. mm_profile.c:166-167 -->
  <network-ringback active="true"/>

  <!-- VENDOR ADDITION, borrowing a real 3GPP concept from the wrong plane.
       CAMEL Subscription Info (CSI) is HSS→S-CSCF subscriber data for CS-domain
       triggering (TS 23.078/29.002), not a Sh RepositoryData/simservs element;
       here it rides inside the simservs document purely for delivery convenience
       to the IM-SSF sidecar. mm_profile.c:168-173 -->
  <camel-subscription-info active="true">
    <service-key>101</service-key>
  </camel-subscription-info>

</simservs>
```

## 3. Parameter status table

| XML element / attribute | 3GPP spec | Status | Parser | Notes |
|---|---|---|---|---|
| `<call-source>` | — (none) | **Vendor addition** | `mm_profile.c:98` | Routing input for number analysis, not a supplementary service. |
| `<originating-identity-presentation-restriction active>` (OIR) | TS 24.607 | **Partially implemented** | `mm_profile.c:101` | `active` boolean read; `<default-behaviour>` child ignored. |
| `<originating-identity-presentation>` (OIP) | TS 24.607 | **Implemented (implicit)** | n/a — [`FEATURES.md:347`](FEATURES.md) | No element needed: PAI passes through untouched when OIR is off. Nothing to add. |
| `<communication-diversion active>` + `<rule>` (CDIV: CFU/CFB/CFNR/CFNRc) | TS 24.604 | **Implemented (simplified schema)** | `mm_profile.c:105` | Flat `<rule><conditions/><target/>` in place of the common-policy `<ruleset><rule><conditions/><actions><forward-to>` structure. |
| CDIV condition `<not-registered/>` | TS 24.604 | **Not implemented** | — | Only `<busy/>`, `<no-answer/>`, `<not-reachable/>`, and "none" (⇒ CFU) are recognized; distinct not-registered condition is missing. |
| CDIV condition `<media>`, `<rule-deactivated/>` | TS 24.604 | **Not implemented** | — | Not recognized by `mm_profile_parse()`. |
| CDIV `<forwarded-to-uri-restriction>` / notify-caller flag | TS 24.604 | **Not implemented** | — | No per-target notification-suppression flag. |
| `<incoming-communication-barring active>` + rules (ICB) | TS 24.611 | **Implemented** | `mm_profile.c:129`, `parse_bar_rules` `mm_profile.c:75` | Rule conditions: `<anonymous/>`, `<match>` (PCRE), `<category>`. |
| `<outgoing-communication-barring active>` + rules (OCB) | TS 24.611 | **Implemented** | `mm_profile.c:134` | Same rule grammar as ICB. |
| `<anonymous-communication-rejection active>` (ACR) | TS 24.611 | **Partially implemented (wrong placement)** | `mm_profile.c:82` (as `<anonymous/>` condition inside ICB) | 3GPP models ACR as its own top-level simservs element, not an ICB rule condition. Functionally equivalent but not schema-conformant. |
| `<communication-waiting active>` (CW) | TS 24.615 | **Implemented** | `mm_profile.c:139` | Boolean only. |
| `<communication-hold>` (HOLD) | TS 24.610 | **Not implemented — missing** | — | No element, no code path anywhere in `mm_profile.c`/`mm_services.c`. |
| `<advice-of-charge active>` + `<type>` (AoC) | TS 24.647 | **Implemented (simplified)** | `mm_profile.c:146` | `type` ∈ `aoc-s`\|`aoc-d`\|`aoc-e`\|`all`; real schema nests this differently but semantics match. |
| `<message-waiting-indication>` (MWI) | TS 24.606 | **Not sourced from Sh at all** | `mm_supp_mwi()`, `src/mm_supp.c` | MWI state is pushed via the `mmtel mwi` API from an external voicemail platform, never read from the HSS profile — [`FEATURES.md:498`](FEATURES.md). No simservs element consumed. |
| `<conference>` (CONF) | TS 24.605 | **Not gated by HSS data** | `src/mm_supp.c` | Purely config-driven (`<conference factory-uri-match>` in `mmtel.conf`); no per-subscriber HSS enable/disable flag is read at all. |
| `<terminating-identity-presentation-restriction active>` (TIR) | TS 24.608 | **Partially implemented** | `mm_profile.c:154` | Boolean only, same `<default-behaviour>` gap as OIR. |
| `<terminating-identity-presentation active>` (TIP) | TS 24.608 | **Implemented** | `mm_profile.c:156` | Boolean subscription flag. |
| `<explicit-communication-transfer active>` (ECT) | TS 24.629 | **Partially implemented** | `mm_profile.c:158` | Single permission flag; no blind/attended distinction or transferee-side flags. |
| `<flexible-alerting>` (FA) | TS 24.604 Annex | **Not implemented — missing** | — | No element, no code. |
| `<malicious-communication-identification>` (MCID) | TS 24.616 | **Not implemented — missing** | — | No element, no code. |
| `<customized-alerting-tone>` (CAT) | TS 24.182 | **Not implemented per-spec** | — | Codebase has a *vendor* substitute (`<personal-ringback>`/`<network-ringback>`), structurally different from the TS 24.182 CAT schema. |
| `<completion-of-communication-on-busy-subscriber/no-reply>` (CCBS/CCNR) | TS 24.6xx | **Not implemented — missing** | — | No element, no code. |
| `<closed-user-group>` (CUG) | TS 24.654 | **Not implemented — missing** | — | No element, no code. |
| `<roaming-allowed active>` | — (none; TS 23.401/24.229 is network-side) | **Vendor addition** | `mm_profile.c:143` | Inverse logic: presence + `active="false"` suppresses LBO/TRF; absent ⇒ allowed. |
| `<srvcc active>` | — (none; SRVCC eligibility is SCC-AS/IFC subscription, TS 23.237) | **Vendor addition** | `mm_profile.c:152` | Drives the B2BUA anchor gate (`mm_anchor_needs()`). |
| `<personal-ringback active>` + `<media-code>` | — (vendor PRBT) | **Vendor addition** | `mm_profile.c:160` | See CAT row above for the actual spec gap this stands in for. |
| `<network-ringback active>` | — (none) | **Vendor addition** | `mm_profile.c:166` | AS-generated ringback / LBT, no subscriber-facing 3GPP counterpart. |
| `<camel-subscription-info active>` + `<service-key>` | TS 23.078/29.002 CSI (wrong transport plane) | **Vendor addition (misplaced)** | `mm_profile.c:168` | Real CAMEL/IN Subscription Info is CS-domain HSS→S-CSCF data, not Sh RepositoryData; embedded here only to reach the IM-SSF sidecar. |

## 4. Missing per 3GPP — what a compliant HSS response would still need

None of the items below have any parsing code today. To bring the document
toward literal TS 24.6xx/24.623 coverage, they would need to be added as new
top-level children of `<simservs>`, in the same flat style as the existing
elements (to stay consistent with the "pragmatic subset" the codebase already
chose over full common-policy XCAP):

```xml
<simservs>
  ...
  <communication-hold active="true"/>                          <!-- TS 24.610, HOLD -->
  <flexible-alerting active="true">                             <!-- TS 24.604 Annex, FA -->
    <target>sip:group@ims.example</target>
  </flexible-alerting>
  <malicious-communication-identification active="true"/>       <!-- TS 24.616, MCID -->
  <customized-alerting-tone active="true">                      <!-- TS 24.182, CAT -->
    <rule><conditions><match>\+1212.*</match></conditions><tone>ct-vip</tone></rule>
  </customized-alerting-tone>
  <completion-of-communication-on-busy-subscriber active="true"/> <!-- CCBS -->
  <completion-of-communication-on-no-reply active="true"/>        <!-- CCNR -->
  <closed-user-group active="true">                              <!-- TS 24.654, CUG -->
    <group-id>1001</group-id>
  </closed-user-group>
</simservs>
```

Each would need: (1) a struct field in `mmtel_session_profile_t`
([`mm_profile.h`](../src/mm_profile.h)), (2) a `switch_xml_child()` read in
`mm_profile_parse()` ([`mm_profile.c:89`](../src/mm_profile.c)), (3) enforcement
logic in `mm_services.c`/`mm_supp.c`. None of that exists yet — this is a gap
list, not a "silently supported" claim.

## 5. Additional (non-3GPP) parameters — where they belong in the XML body

`<call-source>`, `<roaming-allowed>`, `<srvcc>`, `<personal-ringback>`,
`<network-ringback>`, and `<camel-subscription-info>` are currently siblings of
the standard MMTEL elements, flat inside `<simservs>` (§2). That works for
`mm_profile_parse()` because it does unqualified `switch_xml_child()` lookups,
but it is **not schema-safe**: the real TS 24.623 XSD only tolerates foreign
content via an `xs:any namespace="##other"` extension point at the **end** of
the `<simservs>` content model, and only in a non-default namespace. Mixing
unnamespaced vendor tags among the standard ones, as done today, would fail
strict XSD validation against the published schema and risks colliding with a
future 3GPP element of the same local name (e.g. a future release could define
its own `<srvcc>` service).

Recommended placement, no parser behavior change required since
`switch_xml_child()` matches by local name regardless of namespace or position:

```xml
<simservs>
  <!-- ... all standard TS 24.6xx elements first ... -->

  <mmtel-ext:extension xmlns:mmtel-ext="urn:mod-mmtel:vendor-simservs">
    <mmtel-ext:call-source>csDelhi</mmtel-ext:call-source>
    <mmtel-ext:roaming-allowed active="false"/>
    <mmtel-ext:srvcc active="true"/>
    <mmtel-ext:personal-ringback active="true">
      <mmtel-ext:media-code>tone_stream://%(2000,4000,440,480)</mmtel-ext:media-code>
    </mmtel-ext:personal-ringback>
    <mmtel-ext:network-ringback active="true"/>
    <mmtel-ext:camel-subscription-info active="true">
      <mmtel-ext:service-key>101</mmtel-ext:service-key>
    </mmtel-ext:camel-subscription-info>
  </mmtel-ext:extension>
</simservs>
```

Adopting this would require `mm_profile_parse()` to look inside
`<mmtel-ext:extension>` for these six fields instead of directly under the
root — a small, mechanical change, but it is **not** made in the current code;
today they must stay flat, unnamespaced, top-level children exactly as shown
in §2 for `mm_profile_parse()` to find them.

## 6. Summary

- The Sh `Data-Reference=0 RepositoryData` envelope (`<Sh-Data><RepositoryData>…`)
  defined by TS 29.328, a bare `<simservs>` document, and namespace-prefixed
  variants of either are all auto-detected and unwrapped by this module — no
  HSS-side patching required (§1).
- 11 of ~17 standard MMTEL simservs services have some implementation (OIP,
  OIR, CDIV, ICB, OCB, ACR, CW, AoC, TIR, TIP, ECT); most are boolean/simplified
  subsets of the full schema (§3).
- HOLD, FA, MCID, CAT (proper TS 24.182 form), CCBS/CCNR, and CUG are entirely
  unimplemented (§4).
- 6 elements (`call-source`, `roaming-allowed`, `srvcc`, `personal-ringback`,
  `network-ringback`, `camel-subscription-info`) are vendor additions with no
  3GPP simservs counterpart, currently placed unnamespaced among the standard
  elements; §5 gives the schema-safe extension-point placement if strict XSD
  conformance is ever required.
