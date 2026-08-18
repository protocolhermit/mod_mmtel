# mod_mmtel — Features, Implementation & Call Flows

This document catalogues every feature implemented in `mod_mmtel` (the FreeSWITCH
IMS MMTel/SCC Application Server), explains how each is implemented in the C
source, lists its configuration parameters, and gives Mermaid flow/sequence
diagrams for the pipeline, each facility, and the major call scenarios.

Companion documents (do not duplicate — cross-reference):
- [`ARCHITECTURE.md`](ARCHITECTURE.md) — module decomposition, event model, config lifecycle.
- [`CONFIGURATION.md`](CONFIGURATION.md) — exhaustive `mmtel.conf` / `diameter.conf` parameter reference.
- [`../README.md`](../README.md) — accepted limitations and operational notes.
- [`../HANDOFF.md`](../HANDOFF.md) — build history, per-sub-project delivery notes, post-review fixes.
- [`../mmtel.md`](../mmtel.md) — original design/roadmap specification.

Status: all of `mmtel.md`'s sub-projects (SP1–SP12), the SP13 MPS-charging
enhancement, the SRVCC-variants completion, and ICS are merged to `master`.

## Table of contents

1. [Architecture in one picture](#1-architecture-in-one-picture)
2. [The master call pipeline](#2-the-master-call-pipeline)
3. [Feature catalogue](#3-feature-catalogue)
   1. [Number analysis & routing](#31-number-analysis--routing)
   2. [Config generations & hot reload](#32-config-generations--hot-reload)
   3. [Sh subscriber profile & Redis caching](#33-sh-subscriber-profile--redis-caching)
   4. [OIP/OIR — identity presentation/restriction](#34-oipoir--identity-presentationrestriction)
   5. [CDIV — communication diversion](#35-cdiv--communication-diversion)
   6. [Communication barring / ACR](#36-communication-barring--acr)
   7. [Call waiting (CW)](#37-call-waiting-cw)
   8. [Advice of Charge (AoC)](#38-advice-of-charge-aoc)
   9. [MWI — message waiting indication](#39-mwi--message-waiting-indication)
   10. [CONF — ad-hoc conferencing](#310-conf--ad-hoc-conferencing)
   11. [Ro online charging](#311-ro-online-charging)
   12. [SCC-AS B2BUA anchor, TIP/TIR, ECT](#312-scc-as-b2bua-anchor-tiptir-ect)
   13. [SRVCC family](#313-srvcc-family)
   14. [MRFP media: announcements, RBT, PRBT](#314-mrfp-media-announcements-rbt-prbt)
   15. [Registration state & multi-device forking](#315-registration-state--multi-device-forking)
   16. [Identity extras: wildcard IMPU, LNP, ENUM](#316-identity-extras-wildcard-impu-lnp-enum)
   17. [Emergency sessions & MPS](#317-emergency-sessions--mps)
   18. [STIR/SHAKEN](#318-stirshaken)
   19. [Roaming: LBO / TRF](#319-roaming-lbo--trf)
   20. [Lawful Interception (X1/X2/X3)](#320-lawful-interception-x1x2x3)
   21. [IM-SSF legacy IN/CAMEL hook](#321-im-ssf-legacy-incamel-hook)
   22. [ICS: T-ADS + I2/Gm CS-origination](#322-ics-t-ads--i2gm-cs-origination)
   23. [HA clustering + geo-redundancy/DR](#323-ha-clustering--geo-redundancydr)
   24. [External policy hooks](#324-external-policy-hooks)
4. [Call-scenario flow diagrams](#4-call-scenario-flow-diagrams)
5. [Configuration quick reference](#5-configuration-quick-reference)
6. [Accepted limitations summary](#6-accepted-limitations-summary)

---

## 1. Architecture in one picture

```mermaid
flowchart LR
    UE["UE / MSC-Server"] -- ISC / SIP --> KAM["Kamailio S-CSCF"]
    KAM -- ISC (iFC route) --> FS["FreeSWITCH + mod_mmtel"]
    FS -- Sh (UDR/PNR) --> DIA["mod_diameter"]
    FS -- Ro (CCR) --> DIA
    DIA -- Sh --> HSS[("HSS")]
    DIA -- Ro --> OCS[("OCS")]
    FS -- profile/reg/anchor/warrant state --> REDIS[("Redis / Redis Cluster")]
    FS -- egress originate --> KAM
    FS -. "mmtel::imssf event" .-> SIDECAR["SS7/SIGTRAN sidecar\n(separate process)"]
    FS -. "X2/X3 (local sink or LIG)" .-> LIG[("LI Gateway")]
```

`mod_mmtel` never links `mod_diameter` or an SS7 stack — it consumes Diameter
through the public `diameter_request` app / `diameter` API, and only *emits*
events for the IM-SSF sidecar and the LI gateway. Media stays end-to-end
(`bypass_media=true`) except for the narrow set of calls that need a real
B2BUA leg (SRVCC/TIR/TIP/ECT-eligible subscribers, PRBT/ringback, roaming TRF,
or an active `iri+cc` LI warrant) — see [§3.12](#312-scc-as-b2bua-anchor-tiptir-ect).

---

## 2. The master call pipeline

Every ISC leg is routed to the `mmtel_inbound` dialplan app
(`data="direction=orig|term"`), implemented by `mmtel_inbound_function` in
[`mod_mmtel.c`](../src/mod_mmtel.c). This is the single entry point all
features hang off of:

```mermaid
flowchart TD
    A([mmtel_inbound invoked]) --> B{Config gen +\nnumber-analysis\navailable?}
    B -- no --> B1[hangup NORMAL_TEMPORARY_FAILURE]
    B -- yes --> C{"R-URI user-part matches\nstn-sr / reverse-stn / e-stn-sr?"}
    C -- yes --> C1["mm_anchor_srvcc()\n(§3.13 SRVCC swap)"]
    C1 --> C2{swapped?}
    C2 -- yes --> C3([return: handover done])
    C2 -- no --> C4[hangup NO_ROUTE\n404/305]
    C -- no --> D["Derive served IMPU\nterm: Request-URI  orig: P-Asserted-Identity\ncanonicalize"]
    D --> E["mm_ics_i2_check()\nI2/Gm trunk recognition (§3.22)"]
    E --> F["mm_emerg_classify()\nemergency/MPS (§3.17)"]
    F --> G["mm_li_check()\nwarrant lookup, setup IRI (§3.20)"]
    G --> H["mm_profile_get()\nSh UDR + Redis cache (§3.3)"]
    H --> I["mm_analysis_run() x2\ncaller + callee (§3.1)"]
    I --> J{term?}
    J -- yes --> J1["mm_resolve_run()\nLNP/ENUM (§3.16);\nre-analyze on RN if ported"]
    J -- no --> K
    J1 --> K["mm_roam_classify()\nLBO/TRF policy (§3.19)"]
    K --> L{"term &&\nstir.vs_enabled?"}
    L -- yes --> L1["mm_stir_verify()\n-> mmtel_verstat (§3.18)"]
    L -- no --> M
    L1 --> M{"term && spam\nconfigured & not\nemergency/MPS?"}
    M -- yes --> M1{"score >= threshold?"}
    M1 -- yes --> M2["announce / reroute\nto voicemail / reject"]
    M2 --> M3([return])
    M1 -- no --> N
    M -- no --> N["mm_services_check_barring()\nbypassed for emergency/MPS\n(§3.6); mm_services_apply_oir() (§3.4)"]
    N --> O{verdict allow?}
    O -- no --> O1["announce + respond 433/603\n+ hangup + IRI(barring) + IM-SSF(ss)"]
    O1 --> O2([return])
    O -- yes --> P{dry_run?}
    P -- yes --> P1([return: probe only])
    P -- no --> Q["Registration gating:\nbusy snapshot, dialog_incr (§3.15)"]
    Q --> R{"anchor needed?\nsrvcc/tir/tip/ect/prbt/rbt\n|| roam TRF || LI cc || EATF emerg\n(and NOT I2)"}
    R -- yes --> R1["mmtel_anchor=1, node_id,\nPRBT/RBT vars, mm_li_cc_attach()"]
    R -- no --> S
    R1 --> S{"R-URI is the\nCONF factory URI?"}
    S -- yes --> S1["mm_supp_conf_route()\n(§3.10)"]
    S1 --> S2([return])
    S -- no --> T{"!term &&\nstir.as_enabled?"}
    T -- yes --> T1["mm_stir_sign()\n-> mmtel_identity (§3.18)"]
    T -- no --> U
    T1 --> U["mm_imssf_fire(SETUP)\n(§3.21)"]
    U --> V["mm_services_route()\nCDIV/T-ADS/CW/fork/dial/bridge\n+ Ro charging (§3.11, §4.2-4.4)"]
    V --> W([return])
```

`mm_services_route` (in [`mm_services.c`](../src/mm_services.c)) is the routing
engine that all the diversion/barring/charging/anchoring outputs above feed
into; its own internal loop is diagrammed in [§4.2](#42-terminating-call-with-cdiv-chain).

Ten `switch_event_bind` handlers registered at module load extend the pipeline
past the initial leg (see [ARCHITECTURE.md §5](ARCHITECTURE.md#5-state--event-model)
for the full table): `CHANNEL_HANGUP_COMPLETE` drives Ro CCR-Terminate, anchor
eviction, dialog-count decrement, LI/IM-SSF teardown records;
`CHANNEL_HOLD`/`CHANNEL_UNHOLD` drive the SRVCC held-slot swap;
`CHANNEL_PROGRESS`/`CHANNEL_PROGRESS_MEDIA` drive alerting-phase SRVCC;
`CUSTOM sofia::transferor` drives ECT; `CUSTOM sofia::register`/`unregister`/`expire`
drive the registrar.

---

## 3. Feature catalogue

### 3.1 Number analysis & routing

**Purpose.** Huawei-style multi-DN-set number analysis: classify a dialled/calling
number against operator-defined local number ranges, resolve which DN-set
applies from the call's *location* (derived from `call-source` and
`P-Access-Network-Info`), then normalize/categorize the number through a
regex-based numbering plan. Designed for O(1) lookup at 100k+ DNs.

**Implementation** (`src/mm_analysis.c`, `mm_analysis.h`, `src/mm_na_db.c`,
`src/mm_na_index.c`, `src/mm_na_match.c`):
- `mm_analysis_build()` reads the number-analysis configuration from a SQLite
  database (DSN configured via `<number-analysis><db dsn="sqlite:///path"/>`)
  using `mm_na_db_load()`, then builds an in-memory index via `mm_na_index_build()`.
  The legacy `<number-analysis>` XML tree is no longer supported; use
  `tools/na_convert.py` to migrate existing configs, then reference the
  generated DB with `<db dsn="..."/>`. See [`sql/na_schema.sql`](../sql/na_schema.sql)
  for the full schema and [`tools/na_convert.py`](../tools/na_convert.py) for migration.
- **DN-set membership** (`mm_na_dnset_lookup()`) is checked in four tiers,
  best match by `(priority, match_len, id)` wins:
  1. **Exact hash** — keyed by the full E.164 string (O(1)).
  2. **Prefix trie** — longest-prefix-first traversal (O(digits)).
  3. **Range segments** — sorted array, binary-searched (O(log n)).
  4. **Regex list** — evaluated in priority order.
  Per-entry metadata key/value pairs (`na_dn_entry_attr`) are loaded alongside
  the DN entry and surfaced as `mmtel_meta_<key>` channel variables on a match.
- **Location resolution** (`resolve_location`): a `pani-rule` matches the
  inbound `P-Access-Network-Info` header's `access-type` and extracts a
  *token* via a named regex capture; the token is then combined with the
  call's `call-source` via a `na_location_rule` (specific token match or
  `NULL token_re` wildcard, ranked by `priority DESC`) to yield a *location*
  string. The location is then mapped to a DN-set name via `na_location_map`,
  or `na_config.default_dn_set_id` if unmapped.
- **Numbering plan** (`apply_plan`): rules are evaluated in `priority DESC,
  seq` order, filtered by `direction` (`calling`|`called`|both); the first
  rule that matches wins, applying an optional substitution and/or a `category`
  tag. A DN-set member uses its dn-set's plan (`na_dn_set.plan_id`); a
  non-member starts at the plan named by `na_config.global_plan_id`.
  **If the selected plan matches no rule, the chain follows
  `na_plan.fallback_plan_id`** (depth-capped at 4, cycles rejected at
  index-build time) rather than leaving the number unclassified.
- Upstream `rn=`/`npdi` parameters on a `tel:`/`sip:` URI are parsed
  (`preparse`) and, if present, the *routing number* (not the dialled digits)
  becomes the analysis subject — an already-ported number is not re-classified
  against the original DN.

**Flowchart:**

```mermaid
flowchart TD
    A["raw input (caller_id_number\nor Request-URI/PAI)"] --> B["preparse():\nstrip scheme/params,\nclean_digits(), parse rn=/npdi"]
    B --> C{"rn= present?"}
    C -- yes --> D["subject = rn (LRN)"]
    C -- no --> E["subject = dialled digits"]
    D --> F
    E --> F["resolve_location():\nPANI access-type/param regex\n-> token -> na_location_rule(call-source,token)\nor wildcard (token_re IS NULL)\nfallback = call-source"]
    F --> G["na_location_map[location] -> dn-set\n(else default_dn_set_id)"]
    G --> H["mm_na_dnset_lookup(): exact hash -> prefix trie -> range segments -> regex list, best by (priority, match_len, id)"]
    H --> I{member?}
    I -- yes --> J["plan = dn-set's plan\n(na_dn_set.plan_id)"]
    I -- no --> K["plan = global plan\n(na_config.global_plan_id)"]
    J --> L["apply_plan(): rules in priority DESC, seq\nfiltered by direction; first match wins\n-> replace + category"]
    K --> L
    L --> N{matched?}
    N -- yes --> M
    N -- "no match" --> O{"plan.fallback_plan_id\npresent? (depth <= 4)"}
    O -- yes --> P["plan = plan.fallback"]
    P --> L
    O -- no --> M
    M(["mm_analysis_result_t:\nnumber, category, location,\ndn_set, member, rule_index,\nattrs (mmtel_meta_*)"])
```

**Config** (`<number-analysis>` in `mmtel.conf` — full reference:
[CONFIGURATION.md §2.3](CONFIGURATION.md#23-number-analysis--digit-analysis--routing)):
`<number-analysis><db dsn="sqlite:///path/to/na.db"/>` — points to a SQLite
database created from [`sql/na_schema.sql`](../sql/na_schema.sql). Migrate
existing XML configs with `python3 tools/na_convert.py legacy.xml > na.sql`.

**Debug API:** `mmtel analyze <number> [calling|called] [call-source=<cs>]
[pani=<hdr>]` — runs the live analysis engine standalone.

---

### 3.2 Config generations & hot reload

**Purpose.** Atomic, zero-downtime configuration reload: in-flight calls keep
running against the config generation they started with, and a broken edit
never takes down the running config.

**Implementation** (`src/mm_config.c`, `mm_config.h`; full two-source model:
[CONFIGURATION.md §1](CONFIGURATION.md#1-how-configuration-is-loaded)):
- `mm_cfg_gen_t` is a refcounted, **immutable** struct holding every
  sub-feature's parsed config (`mm_settings_t st`, `mm_analysis_t *analysis`,
  `mm_identity_t identity`, `mm_emerg_cfg_t emerg`, `mm_stir_cfg_t stir`,
  `mm_roam_cfg_t roam`, `mm_li_cfg_t li`, `mm_imssf_cfg_t imssf`,
  `mm_ics_cfg_t ics`) plus its own memory pool. This part is unchanged by the
  DB migration below.
- `mmtel.conf` itself is now only a **bootstrap stub** (`parse_bootstrap()`):
  Redis connectivity, the `<ha>` block, and two `<db dsn="...">` DSNs — one
  for `<config>` (module configuration), one for `<number-analysis>`. Every
  other section (`settings`, `emergency`, `priority`, `roaming`,
  `lawful-intercept`, `media`, `conference`, `identity`, `stir`, `im-ssf`,
  `registration`) is read from the configuration database by
  [`mm_cfg_db.c`](../src/mm_cfg_db.c) into a flat `mm_cfg_rows_t` row
  snapshot, then converted into the typed structs above by `build_from_rows()`
  and its per-section `load_*()` functions (`load_settings`, `load_identity`,
  `load_emergency`, `load_roaming`, `load_lawful`, `load_stir`, `load_imssf`,
  `load_ics` — the direct successors of the old XML-era `parse_*()`
  functions).
- `mm_config_load_and_swap()` builds a **new** generation entirely off to the
  side (its own pool), validates it fully (bad regex, missing
  `scscf-gateway`, an array cap exceeded (`mm_cfg_list_cap()`), unopenable DN
  file, etc. all fail the build), and only on success does it atomically swap
  the module-global "current" pointer under a mutex. A failed build/validate
  leaves the previously-running generation untouched and returns an error
  string. `gen->source` records where the rows came from: `"db"` or
  `"redis"` — it is never `"xml"`.
- `mm_config_acquire()`/`mm_config_release()` do simple refcounting: the
  pipeline pins a generation for the call's duration, so a reload mid-call
  never yanks config out from under it; the old generation's pool is freed
  once its last reference drops.
- After a successful database load, the row snapshot is cached in Redis at
  `<prefix>:config:rows` — a custom line-oriented codec
  ([`mm_cfg_blob.c`](../src/mm_cfg_blob.c)/`.h`, deliberately FreeSWITCH-free
  so it's unit-testable), **not** serialized XML. This is the **boot-fallback**:
  if the configuration database is unreachable at module load, the last-good
  Redis copy is decoded and used instead (`source="redis"`); on a reload
  (not startup) a database outage just fails the reload and leaves the
  running generation serving.
- The Redis client itself (and the `<ha>` block, [§3.23](#323-ha-clustering--geo-redundancydr))
  is bootstrapped *before* the main config load (it's needed for the fallback
  read), from a minimal parse of just the `<settings>` `redis-*` params —
  these accept `MMTEL_REDIS_HOST`/`_PORT`/`_TIMEOUT_MS`/`_POOL_SIZE`/`_KEY_PREFIX`
  environment overrides and require a full module restart to change (the
  connection pool is not rebuilt by `mmtel reload`).
- **Propagation** to running nodes is handled by the background sync thread
  ([`mm_sync.c`](../src/mm_sync.c), the same thread that drives number-analysis
  live updates, §12): it polls `cfg_config.revision` every `poll-interval`
  seconds and rebuilds (via `mm_config_load_and_swap(0, ...)`) whenever the
  database revision is ahead of the running generation's `cfg_revision`. A
  Redis pub/sub hint on the `mmtel:invalidate` channel wakes the thread early
  (subject to a debounce window) so most changes land in under a second
  instead of waiting for the poll; the payload is never parsed for meaning —
  it is purely a "check now" nudge, so a dropped, duplicated, or malformed
  message only costs latency, never correctness, because the poll always
  converges.

**API:** `mmtel reload` (build+validate+swap+refresh Redis copy — the
genuinely *unconditional* rebuild, ignoring the revision), `mmtel cfg-sync` /
`mmtel na-sync` (force an immediate sync cycle — still revision-gated, not
unconditional; both names are aliases for the same combined config +
number-analysis cycle), `mmtel status` (dumps every sub-feature's config +
counters from the current generation, including `source=db|redis` and the
sync thread's cycle/rebuild/failure counters).

---

### 3.3 Sh subscriber profile & Redis caching

**Purpose.** Fetch a subscriber's MMTel simservs profile (call forwarding,
barring, OIR, CW, AoC, SRVCC/TIR/TIP/ECT eligibility, PRBT, roaming-allowed,
CAMEL subscription) from the HSS over Sh, and cache it so repeated calls don't
re-dip the HSS.

**Implementation** (`src/mm_profile.c`, `mm_profile.h`):
- `mm_profile_get()`: Redis (`mmtel:prof:<impu>`) → Sh UDR via
  `mod_diameter` (`switch_core_session_execute_application(session,
  "diameter_request", "app=Sh command=UDR ...")`) → `mm_profile_parse()` XML
  simservs parse → re-cache in Redis with `profile-cache-ttl`.
- `on-hss-failure` policy: `continue` (default) — an unreachable HSS or
  missing profile yields an **empty** `mmtel_session_profile_t` (`found=0`,
  every service inactive) and the call proceeds unrestricted; `reject` — the
  call is failed. Overridable per-call via the `mmtel_on_hss_failure`
  channel variable (test seam).
- **Wildcard IMPU** ([§3.16](#316-identity-extras-wildcard-impu-lnp-enum)): on an exact-profile miss (Sh
  3002 + no Redis hit), each `<wildcard match=".." impu="..">` regex is tried
  against the served IMPU; a match adopts the canonical enterprise/umbrella
  profile instead.
- `mmtel_session_profile_t` (`mm_profile.h`) is the parsed-profile struct
  every downstream feature reads: CDIV targets/timers, barring rule arrays
  (`mm_bar_rule_t[8]`, each rule keyed by `anonymous`|`match` regex|`category`),
  `cw_active`, `aoc_active`/`aoc_type`, `srvcc_eligible`, `tir_active`,
  `tip_subscribed`, `ect_allowed`, `prbt_active`/`prbt_code`,
  `network_ringback`, `roaming_suppressed`, `camel_active`/`camel_service_key`.

**Config:** `profile-cache-ttl` (settings), `on-hss-failure` (settings); the
simservs schema fields above are HSS-provisioned data, not `mmtel.conf`.

---

### 3.4 OIP/OIR — identity presentation/restriction

**Spec:** TS 24.607.

**Implementation** (`mm_services_apply_oir()` in `mm_services.c`): if the
subscriber's profile has `oir_active`, sets channel var `mmtel_oir=1`; the
routing loop in `mm_services_route` then adds
`origination_caller_id_name=Anonymous,sip_h_Privacy=id` to the egress
dial-string fragment, so the caller's identity is withheld from the callee's
INVITE. OIP (the non-restricted default) needs no code — the caller's PAI
simply passes through untouched when `oir_active` is false.

Caller-side anonymity detection (`mm_services_caller_anonymous()`) reads RFC
3323 `Privacy` tokens (`id`/`header`/`user`), plus an `anonymous` marker in
`From`/`caller_id_number`/PAI — used both for ACR matching ([§3.6](#36-communication-barring--acr))
and to gate `433 Anonymity Disallowed` vs `603 Decline` on a barring reject.

**Config:** none — driven entirely by the HSS-provisioned `oir_active` simservs flag.

---

### 3.5 CDIV — communication diversion

**Spec:** TS 24.604.

**Implementation** (`mm_divert()` + the routing loop in `mm_services.c`):
- **CFU** (unconditional) fires once, unconditionally, before any ring
  attempt — it is *not* counted against `max-diversions` (§ "Operational
  notes" in the README): `if (term && p->cfu_active) mm_divert(..., 302, ...)`.
- **CFB** (busy) and **CFNR** (no-reply) fire from the `switch_ivr_originate`
  failure branch of the routing loop, gated by cause
  (`cause_is_busy`/`cause_is_noanswer`) and `diversions < max-diversions`.
  CFNR's no-answer timer is per-subscriber (`cfnr_timer`) or falls back to
  the global `no-reply-timer`.
- **CFNRc** (not-reachable) fires from the registration-reachability check in
  `mm_services_route`, but **only** when `reach == MM_REG_UNREACHABLE` *and*
  no `cs-gateway` is configured (T-ADS, [§3.22](#322-ics-t-ads--i2gm-cs-origination), takes
  priority when configured — a live CS breakout beats voicemail diversion).
  `MM_REG_UNKNOWN` (no registration record at all, including a Redis outage)
  is deliberately **not** treated as unreachable, so a subscriber who never
  registered still routes normally instead of false-triggering CFNRc.
- `mm_divert()` re-runs number analysis on the diversion target, appends an
  RFC 4458 `History-Info` entry (`;cause=<code>;index=1.N`) recording the
  diversion chain, and fires the LI/IM-SSF supplementary-service hooks.
- **`max-diversions`** bounds the CFB/CFNR loop only (accepted limitation:
  CFU is unbounded by this counter since it fires once, outside the loop).

**Config:** `max-diversions`, `no-reply-timer` (settings); per-subscriber
`cfu_active`/`cfu_target`, `cfb_active`/`cfb_target`,
`cfnr_active`/`cfnr_target`/`cfnr_timer`, `cfnrc_active`/`cfnrc_target`
(simservs profile — `cfnrc` example in [README §Configuration](../README.md#configuration)).

Flowchart: see [§4.2](#42-terminating-call-with-cdiv-chain) for the full
routing-loop diagram this participates in.

---

### 3.6 Communication barring / ACR

**Spec:** TS 24.611.

**Implementation** (`mm_services_check_barring()` in `mm_services.c`):
- Evaluated once per call, before any routing attempt, against the *peer's*
  E.164/category (`in_bar`/`out_bar` rule arrays, up to 8 rules each,
  direction-selected by `term`).
- A rule matches on exactly one of: `anonymous="true"` (ACR — matches an
  anonymous caller), a PCRE `match` against the peer's E.164, or an exact
  `category` string (from number-analysis categorization, e.g. `national`,
  `international`).
- Verdict: `MM_SVC_ALLOW` (no rule hit), `MM_SVC_REJECT_433` (a terminating
  `anonymous` rule hit → `433 Anonymity Disallowed`, i.e. ACR), or
  `MM_SVC_REJECT_603` (any other hit → `603 Decline`).
- **Bypass:** emergency calls always bypass barring; MPS calls bypass only
  when `<priority bypass-barring="true">` is set ([§3.17](#317-emergency-sessions--mps)).
- On reject (and not a `dry_run` probe call), `mm_media_announce()` plays a
  configured announcement clip as early media before the final response
  ([§3.14](#314-mrfp-media-announcements-rbt-prbt)), then the LI/IM-SSF barring
  hooks fire.

**Config:** per-subscriber `in_bar_active`/`in_bar[]`,
`out_bar_active`/`out_bar[]` (simservs profile, each rule
`anonymous`|`match`|`category`); announcement clips under `<media>`'s
`<announce id="barred"|"acr">`.

**Flowchart:**

```mermaid
flowchart TD
    A([call reaches barring gate]) --> B{emergency\nclassified?}
    B -- yes --> Z1[MM_SVC_ALLOW\nbypass]
    B -- no --> C{"MPS &&\nbypass-barring=true?"}
    C -- yes --> Z1
    C -- no --> D["evaluate in_bar/out_bar\nrules in order"]
    D --> E{rule hit?}
    E -- no --> Z1
    E -- "yes, anonymous\n+ terminating" --> F["MM_SVC_REJECT_433\n(ACR)"]
    E -- "yes, other" --> G["MM_SVC_REJECT_603\n(barring)"]
    F --> H["announce 'acr' clip\n(if configured) + 433"]
    G --> I["announce 'barred' clip\n(if configured) + 603"]
    Z1 --> J([mm_services_apply_oir + continue pipeline])
```

---

### 3.7 Call waiting (CW)

**Spec:** TS 24.615.

**Implementation** (`mm_services.c`, routing loop): reachability is snapshot
*before* the dialog counter is incremented for this call
(`mm_reg_dialog_count(impu) >= 1` → `mmtel_callee_busy`). On the primary
(undiverted, `diversions == 0`) terminating attempt:
- If the callee is genuinely busy (`callee_busy`) **and** `cw_active`, the
  waiting indication is armed: the egress dial-string gets
  `sip_h_Alert-Info='<urn:alert:service:call-waiting>'` instead of failing
  the call — "true busy" gating means an idle callee never sees a spurious
  CW header.
- If busy and **not** `cw_active`, the call is immediately rejected `486
  User Busy` (no ring attempt at all) — matches non-CW terminal behavior.
- **CW takes precedence over CFB**: a `486` from the actual bridge attempt
  while `cw` was armed logs `MM_CW cfb_suppressed=1` and does *not* divert,
  even if `cfb_active` — CFB only fires when the callee wasn't offered CW.

**Config:** per-subscriber `cw_active` (simservs `<communication-waiting>`).

---

### 3.8 Advice of Charge (AoC)

**Spec:** TS 24.647.

**Implementation** (`mm_aoc_send()` in `mm_charging.c`): renders the OCS's
`Cost-Information` AVP (RFC 4006 AVP 423 — surfaced generically by
`mod_diameter` as `diameter_avp_Cost-Information_*` channel vars, **no
mod_diameter change needed**) into an `application/vnd.etsi.aoc+xml` SIP
`INFO` (`uuid_send_info`) toward the caller. Fired at three points, gated by
the subscriber's provisioned `aoc_type` (`aoc-s`|`aoc-d`|`aoc-e`|`all`):
- **AoC-S** (tariff at answer) — from the routing loop right after
  `switch_ivr_originate` succeeds.
- **AoC-D** (running cost per interval) — from `mm_quota_fire`'s CCR-Update tick.
- **AoC-E** (final cost) — from `mm_charging_stop()` at teardown.

**Config:** per-subscriber `aoc_active`/`aoc_type` (simservs
`<advice-of-charge>`); no `mmtel.conf` parameter (delivery is unconditional
once the profile enables it — the AVP contract lives entirely in
`diameter.conf`'s Ro command template, see
[CONFIGURATION.md §3.3](CONFIGURATION.md#33-applications--per-application-command-templates)).

---

### 3.9 MWI — message waiting indication

**Spec:** TS 24.606.

**Implementation** (`mm_supp_mwi()` in `mm_supp.c`): fires a `MESSAGE_WAITING`
FreeSWITCH event, which `mod_sofia` turns into an out-of-dialog SIP `NOTIFY`
with an `application/simple-message-summary` body toward the subscriber's
registered contact/GRUU (falling back to the bare IMPU if unregistered,
[§3.15](#315-registration-state--multi-device-forking)).

**API:** `mmtel mwi <impu> messages-waiting=yes|no [voice-new=N voice-old=N
account=<uri>]` — the trigger is external (a voicemail platform or
provisioning system), not a mod_mmtel-internal event.

---

### 3.10 CONF — ad-hoc conferencing

**Spec:** TS 24.605.

**Implementation** (`mm_supp.c`): a call to the configured conference-factory
Request-URI (`<conference factory-uri-match="...">`, PCRE against the
R-URI) is detected by `mm_supp_is_conf()` **inside** the main pipeline
(after barring/ACR/OIR, so a barred caller still can't reach the room) and
routed by `mm_supp_conf_route()` into a per-factory-user-part local
`mod_conference` room (`room-prefix` + caller-derived suffix) instead of the
normal CDIV/route/bridge path. `<media mode>` (shared with
[§3.14](#314-mrfp-media-announcements-rbt-prbt)) is the single knob that would
redirect this to an external MRFP in a future `mode="mrfp"` build; today
`local` mixes via FreeSWITCH's own `mod_conference`.

**Config:** `<conference factory-uri-match="..."><param name="room-prefix"
value="...">`.

---

### 3.11 Ro online charging

**Spec:** 3GPP Ro (Diameter Credit-Control, RFC 4006/6733), TS 32.299.

**Implementation** (`src/mm_charging.c`):
- **CCR-Initial** (`mm_charging_start`): fired once per call, *before* any
  callee is rung (credit reserved while the caller is still unanswered). A
  `4012` (explicit OCS deny) or an unreachable OCS under `on-ocs-failure=
  terminate` (default) rejects the call with `603 Decline` and no callee is
  ever dialled. `on-ocs-failure=continue` proceeds **without** an active
  charging session (fail-open, accepted tradeoff — see
  [README limitations](../README.md#operational-notes--known-limitations)).
  A granted `CC-Time` window arms the quota-supervision tick.
- **CCR-Update** (`mm_quota_fire`, a `switch_scheduler` task re-armed every
  ~1s): when the granted window elapses, issues a CCR-U reporting **only the
  units consumed in that interval** (RFC 4006 semantics — `mmtel_used_baseline`
  tracks the start of the current window, not cumulative-since-answer). A
  denial or non-positive grant hangs the call up (`ALLOTTED_TIMEOUT`) and
  triggers CCR-Terminate.
- **CCR-Terminate** is driven **exclusively** by the `CHANNEL_HANGUP_COMPLETE`
  event (`mm_charging_on_hangup`), not by any inline code path — a
  bypass-media signal-bridge leg's session is destroyed within milliseconds
  of hangup, so an event-bus handler reading `variable_*` event headers is
  the only mechanism that reliably fires (five other approaches were tried
  and failed during SP1 development — see
  [HANDOFF.md "What Didn't Work"](../HANDOFF.md#what-didnt-work-do-not-repeat)).
  `mmtel_ccr_t_sent` makes this idempotent against the inline
  route-fail/cutoff paths that also close the reservation
  (`mm_charging_stop`).
- **Mid-call party-change CCR-Update** (`mm_charging_ccr_update`,
  `send_ccr_update`): a distinct entry point used by SRVCC handover and ECT
  to emit a CCR-U on the pinned `diameter_session_id` when the call's
  carrying leg changes, without touching the quota-window timer. An
  empty-`Session-Id` CCR-U is **never sent** — a protocol-invalid situation
  (e.g. a leg whose CCR-I never established, or an SRVCC race) instead logs
  `MM_CHARGING ccr-u skipped ... no-session-id`.
- **MPS charging-supervision exemption** (SP13, `<priority
  bypass-charging-deny="true">`): an MPS-classified session is exempted from
  the OCS-unreachable/CCR-failure deny path at **both** CCR-Initial and
  CCR-Update — the call proceeds with a synthetic 30s grant instead of being
  cut off. An **explicit `4012`** from a *reachable* OCS is never bypassed at
  either site — MPS priority does not override the OCS's own billing
  decision.

**Config:** `on-hss-failure` n/a here; `on-ocs-failure` (`terminate`|
`continue`), `<priority bypass-charging-deny="true">` (SP13; default off).

**Flowchart:**

```mermaid
flowchart TD
    A([mm_charging_start: CCR-I]) --> B{"mmtel_no_charge?\n(emergency)"}
    B -- yes --> Z0["skip Ro entirely\nMM_CHARGING skipped"]
    B -- no --> C["diameter_request app=Ro\ncommand=CCR type=1"]
    C --> D{result == OK?}
    D -- no --> E{"MPS &&\nbypass-charging-deny?"}
    E -- yes --> F[proceed, exempt-counter++]
    E -- no --> G{on-ocs-failure}
    G -- continue --> F
    G -- terminate --> H["reject: 603 Decline\nno callee rung"]
    D -- yes --> I{code == 4012?}
    I -- yes --> H
    I -- no --> J["mmtel_charging_started=1\narm quota tick (1s)"]
    J --> K(["call proceeds to routing\n(mm_services_route)"])
    F --> K
    K -.-> L["mm_quota_fire (~1s tick)"]
    L --> M{window elapsed?}
    M -- no --> L
    M -- yes --> N["CCR-U type=2,\nused = this-interval only"]
    N --> O{granted > 0\nand not 4012?}
    O -- yes --> P[re-arm window] --> L
    O -- "no (or MPS\nexempt)" --> Q{"MPS exempt\napplies?"}
    Q -- yes --> P
    Q -- no --> R["hangup ALLOTTED_TIMEOUT\n+ CCR-T (mm_charging_stop)"]
    K -.-> S["CHANNEL_HANGUP_COMPLETE"]
    S --> T["mm_charging_on_hangup:\nCCR-T (idempotent via\nmmtel_ccr_t_sent)"]
```

---

### 3.12 SCC-AS B2BUA anchor, TIP/TIR, ECT

**Spec:** TS 23.237 (SCC AS), TS 24.608 (TIP/TIR), TS 24.629 (ECT).

**Why a B2BUA at all.** `mod_mmtel` normally runs `bypass_media=true` — a pure
signal bridge, not a real B2BUA — because it never needs to touch the
backward `200 OK` or mid-dialog SIP path. But TIR (privacy on the *backward*
200 OK), SRVCC (mid-dialog leg swap), and ECT (owning an in-dialog `REFER`)
all need `mod_mmtel` to actually **originate** both legs and own both
dialogs. A design spike (documented in
[SPIKE_FINDINGS.md](../SPIKE_FINDINGS.md)) proved `bypass_media`/`proxy_media`
channel vars cannot inject a header into a bridged leg's 200 OK — only a full
`switch_ivr_originate` B2BUA leg can.

**Implementation** (`src/mm_anchor.c`, `mm_anchor.h`, `src/mm_transfer.c`):
- **Anchor gate** (`mm_anchor_needs()`): a call takes the full-media anchored
  path only if the subscriber profile has `srvcc_eligible`, `tir_active`,
  `tip_subscribed`, `ect_allowed`, `prbt_active`, or `network_ringback` —
  every other call stays on the cheap `bypass_media` fast path. (An
  `atcf_anchored` flag — set when the sibling `mod_atcf` module's
  `X-ATCF-Anchor` header is present — narrows this to suppress *only* the
  `srvcc_eligible` reason, since ATCF already owns that call's access-leg
  anchoring; ECT/TIR/TIP/PRBT/ringback still anchor here regardless.)
- **Anchor table** (`mm_anchor_ent_t`, node-local `switch_core_hash` keyed by
  served IMPU): each entry holds **two slots** (`mm_anchor_slot_t[2]`,
  `{access_uuid, remote_uuid, held, provisional, emergency}`) — one active
  call plus one held call (call-waiting/consultation-hold pair) per IMPU.
  `mm_anchor_register()` is idempotent (updates a slot already holding the
  same access+remote pair rather than duplicating) and caps at two slots,
  evicting the oldest with a `MM_ANCHOR cap` warning if a third concurrent
  call for the same IMPU appears. A Redis owner-pointer
  (`mmtel:srvcc:active:<impu>`, TTL 3600s, value = `node-id`) lets a cluster
  learn *which node* owns an anchored call for cross-node STN-SR routing (via
  a Kamailio dispatcher/consistent-hash config, not mod_mmtel code).
- **TIP/TIR** (`mm_services_route`, on the anchored path): `tir_active` sets
  `sip_rh_Privacy: id` + a `<sip:anonymous@anonymous.invalid>` PAI on the
  *backward* 200 OK toward the originating S-CSCF; `tip_subscribed=false`
  withholds the connected identity the same way (TIP governs whether the
  transferee is even shown a P-A-I at all).
- **ECT** (`mm_transfer_on_refer`, bound to the `sofia::transferor` event
  fired for an in-dialog `REFER` on an anchored leg):
  - **Blind** (`variable_transfer_destination="blind:<target>"`): re-checks
    `ect_allowed` + barring against the target, then `uuid_transfer`s the
    *remote* leg to the new target via the `scscf` gateway (keeping that
    leg's Ro session), appends an RFC 4458 `History-Info` (`cause=302`), and
    releases the transferor's access leg (`uuid_kill`).
  - **Attended** (`att_xfer_destination_peer_uuid` present, no
    `transfer_destination`): target number is read from the consultation
    session's own caller profile; `uuid_bridge`s the transferor's far end to
    the consultation peer.
  - Both paths emit a party-change **CCR-Update** — resolved against the
    **anchor access leg** (which holds the pinned `diameter_session_id`), not
    the consultation/remote leg, a bug caught and fixed post-merge (see
    [HANDOFF.md SP3 "Post-merge fix"](../HANDOFF.md#post-merge-fix-systematic-debugging-of-a-code-review-commit-13e3b18)).
  - **I2-originated calls** (no anchor leg exists at all — signaling-only,
    [§3.22](#322-ics-t-ads--i2gm-cs-origination)) get the rights/barring check
    and a CCR-U only; FreeSWITCH's own native REFER handling already
    completes the transfer at the SIP level for these.
  - **Accepted limitation:** AS-side barring enforcement is
    checked-and-logged (`MM_ECT reject reason=barred`) but not enforced at
    the media plane — `fire-transfer-events=true` makes FreeSWITCH execute
    the REFER concurrently with raising the event (the AS can't own it
    exclusively), while `disable-transfer=true` blocks the event from firing
    at all. Real enforcement relies on the S-CSCF re-applying barring when
    the transfer INVITE re-traverses it.

**Config:** none beyond profile flags — `mm_anchor.c` has no `mmtel.conf`
block of its own; `anchor-media-mode` (settings, always `"full"` today) is
parsed but not otherwise branched on.

---

### 3.13 SRVCC family

**Spec:** TS 23.216 / 23.237 / 24.237.

All four SRVCC variants below are parameterizations of one function,
`mm_anchor_srvcc(session, gen, served_impu, mm_srvcc_xfer_t{dir, emergency})`,
dispatched from a single trigger-matching block at the very top of
`mmtel_inbound_function` (before profile fetch, before anything else — a
transfer INVITE is recognized purely by its Request-URI user-part matching a
configured STN-SR value).

| Variant | Trigger config | `xfer.dir` | `xfer.emergency` |
|---|---|---|---|
| Forward SRVCC (PS→CS) | `stn-sr` | `PS_TO_CS` | 0 |
| Reverse SRVCC (CS→PS) | `reverse-stn` | `CS_TO_PS` | 0 |
| Emergency SRVCC (EATF) | `e-stn-sr` (gated by `eatf="true"`) | `PS_TO_CS` | 1 |

**Core swap logic** (`mm_anchor_srvcc()` in `mm_anchor.c`):
1. Snapshot the IMPU's active + held slots under lock (`pick_active_held()`
   — newest used-and-not-held slot is active; the other used slot is held; a
   lone held slot promotes to active so single-session SRVCC is unaffected).
2. If no active slot is found on *this* node: check the Redis owner-pointer —
   if another node owns it, reject with `MM_SRVCC reject reason=wrong-node`
   (caller responds `305 Use-Proxy` pointing at the owner); if no owner
   exists anywhere, reject `reason=no-call` (`404`).
3. **Active call:** `carry_charging()` copies the pinned `diameter_session_id`
   (+ caller number, CC-sequence, used-baseline) from the dying access leg
   onto the new STN-SR leg; `uuid_bridge` re-points the surviving **remote**
   leg at the new (CS or PS) leg; `uuid_kill` releases the old access leg;
   `mm_charging_ccr_update(session, "srvcc")` fires the party-change CCR-U.
4. **Held call** (if present, multi-session extension): charging is carried
   onto its own **surviving remote** leg (not the shared CS leg — that one
   already carries the active call's Session-Id), that remote stays parked
   (no re-bridge), its old access leg is killed, and its own CCR-U fires
   (`"srvcc-held"`). One CCR-U per transferred call — `MM_SRVCC swap ...
   sessions=2 old_bye=2` in the log when both are present.
5. Both slots' `access_uuid` are repointed at the new shared leg (clearing
   `provisional`).

**Variant-specific behavior:**
- **Multi-session** (active+held under one STN-SR) needed no separate
  trigger — it's just what happens when step 4 finds a held slot. Post-
  handover, an `UNHOLD` on the now-shared CS leg (`mm_anchor_on_hold`,
  detecting both slots pointing their `access_uuid` at the same UUID) swaps
  which remote is bridged vs parked (`MM_SRVCC retrieve`) — a genuine
  call-waiting swap performed entirely over the single CS leg.
- **Reverse SRVCC** is the same function with `dir=CS_TO_PS`; the only
  difference is which config URI triggers it and a `reverse=1` counter bump.
- **Alerting-phase SRVCC** (pre-answer handover): `mm_anchor_on_progress()`
  (bound to `CHANNEL_PROGRESS`/`CHANNEL_PROGRESS_MEDIA`) registers a
  **provisional** anchor slot as soon as the b-leg starts ringing — before
  `switch_ivr_originate` even returns — so an STN-SR arriving mid-alert can
  still find and swap the call. (Empirically, the served UE's own a-leg
  lacks `Other-Leg-Unique-ID` at progress time; the code falls back to
  reading it off the *peer* session when the direct event doesn't carry it —
  see the code comment in `mm_anchor_on_progress` for the exact mechanism.)
  `act_prov` flowing through to the swap increments the `alerting` counter.
- **vSRVCC** (video-carrying SRVCC) is pure observability: after the swap,
  the code checks `CF_VIDEO` on the surviving remote leg and bumps a counter
  if set — media renegotiation (video m-line dropping to port 0 if the CS
  side is audio-only) happens automatically as part of the re-bridge; there
  is no separate code path.
- **Emergency SRVCC / EATF**: gated by `eatf="true"` (this node must be
  provisioned as an Emergency Access Transfer Function). If the E-STN-SR's
  PAI doesn't correlate to any anchored call directly (a real E-CSCF may omit
  a usable C-MSISDN), `lone_emergency_impu()` falls back to an O(n) scan of
  the anchor table for the single IMPU with an `emergency`-flagged slot
  (accepted as fine while anchored-IMPUs-per-node stays in the tens/hundreds).

**Config** (`<settings>` in `mmtel.conf`):

```xml
<param name="stn-sr"      value="sip:+99SRVCC@ims.test"/>  <!-- forward; "" disables -->
<param name="reverse-stn" value="sip:+99RSTN@ims.test"/>   <!-- reverse; "" disables -->
<param name="e-stn-sr"    value="sip:+99ESTN@ims.test"/>   <!-- EATF; only honoured if eatf=true -->
<param name="eatf"        value="false"/>                  <!-- deploy this node as an EATF -->
<param name="node-id"     value="fs-node-1"/>               <!-- UNIQUE per node; Redis owner-pointer -->
```

**API:** `mmtel anchors` (per-slot dump: IMPU, slot#, access/remote UUIDs,
active|held, provisional, age); `mmtel status` `srvcc:` line (`handovers=`,
`reverse=`, `emergency=`, `alerting=`, `video=`, `eatf=on|off`).

**Accepted limitations:** in-flight anchored-call state is node-local RAM,
not reconstructed on a hard node failure ([§3.23](#323-ha-clustering--geo-redundancydr));
dynamic STN-SR negotiation over I1 is out of scope (both sides' STN-SR values
are static config, closed as not-applicable per project memory — an
ATCF-fronted deployment can safely omit `stn-sr` entirely). See the
[flow diagrams in §4.5–§4.9](#45-forward-srvcc-handover-single-session) for
sequence-level detail.

---

### 3.14 MRFP media: announcements, RBT, PRBT

**Implementation** (`src/mm_media.c`, `mm_media.h`): a shared
`mm_media_mode()` seam (`"local"`|`"mrfp"`) backs three distinct facilities;
`local` renders everything via native FreeSWITCH media, `mrfp` is a
config-gated stub that falls back to local (a real MRFP pool/H.248 engine
integration is explicitly out of scope, per `mmtel.md` §3.3).
- **Failure/barring announcements** (`mm_media_announce`): plays a
  configured clip (`<announce id="barred"|"acr"|"busy"|"unavailable">`) as
  early media (`183`/`pre_answer`) before the final rejecting response —
  confirmed to work correctly in FreeSWITCH (183-then-6xx reaches the caller
  as the 6xx). Deliberately does **not** anchor — a rejected call never gets
  a second leg, so the clip plays on the inbound leg only.
- **Network RBT** (`<network-ringback>` profile flag): arms FreeSWITCH's
  native `ringback` channel var with the configured tone/file so early media
  plays on the anchored A-leg during alerting.
- **PRBT** (personalized ringback tone, subscriber-provisioned
  `<personal-ringback><media-code>`): same `ringback` mechanism, PRBT takes
  precedence over network RBT when both are set. **Security-critical:** the
  subscriber-provisioned code is validated by `prbt_code_safe()` before
  reaching `ringback` — only a `tone_stream://` URI or a bare
  alphanumeric-ish code (resolved under `prbt-media-dir/<code>.wav`, no `/`
  or `..`) is accepted. This closes an SSRF/command-injection/path-traversal
  hole found in post-merge review (an `http://`/`shout://` code would be
  SSRF, `shell_stream://` would be command execution, `..` would be path
  traversal) — see
  [HANDOFF.md SP4 "Post-merge code review"](../HANDOFF.md#post-merge-code-review--hardening-2026-07-16-commits-921766a-d0b9647).
  Rejection logs `MM_PRBT reject ... unsafe` and falls back to default
  ringback; the call itself still completes.
- Both RBT and PRBT extend `mm_anchor_needs()` — they need the full-media
  anchor to actually play early media on a real B2BUA leg.

**Config** (`<media>` in `mmtel.conf` —
[CONFIGURATION.md §2.8](CONFIGURATION.md#28-media--mrfp-media-prbt-announcements-ringback)):

```xml
<media mode="local">
  <param name="prbt-media-dir" value="/opt/mmtel/prbt"/>
  <announcements>
    <announce id="barred" file="tone_stream://%(600,0,480,620);loops=2"/>
    <announce id="acr" file="..."/> <announce id="busy" file="..."/>
    <announce id="unavailable" file="..."/> <announce id="spam" file="..."/>
  </announcements>
  <ringback tone="tone_stream://%(2000,4000,440,480)"/>
</media>
```

**Debug API:** `mmtel media test <id|prbt:code>`. **Accepted limitation:** an
announcement blocks the session thread for its clip duration — a flood of
anonymous/barred INVITEs against a *configured* clip costs a thread+media
slot each instead of an instant reject; left as-is since announcements are
opt-in by config presence (omit the clip to avoid the exposure).

---

### 3.15 Registration state & multi-device forking

**Spec:** TS 24.229 (third-party REGISTER), TS 23.228 (IMPU/implicit sets).

**Implementation** (`src/mm_reg.c`, `mm_reg.h`):
- **State store**: Redis-only, `mmtel:reg:<impu>` — a tab/newline-delimited
  contact set (`contact\tgruu\texpires\tq\tcall_id`), stale entries filtered
  at read time. No per-subscriber state lives in module RAM, so any
  FreeSWITCH node in a cluster can answer for any subscriber. A fully
  deregistered IMPU keeps its key as an **empty blob with a 300s TTL**
  (`MM_REG_DEREG_RETAIN_S`) — this is the mechanism that distinguishes
  `MM_REG_UNREACHABLE` (record exists, zero live contacts → CFNRc/T-ADS
  eligible) from `MM_REG_UNKNOWN` (no record at all, or Redis down → routes
  normally, never false-triggers CFNRc).
- **Ingestion**: bound to `sofia::register`/`::unregister`/`::expire`
  (`mm_reg_on_register`) for real third-party SIP REGISTER traffic on the
  `isc` profile, plus the `mmtel register`/`unregister` API for
  synthetic/voicemail-server/test triggers. **Empirical finding** (see
  `SPIKE_FINDINGS.md` "S-REG"): the SIP REGISTER event in this FreeSWITCH
  build carries neither `P-Associated-URI` nor a GRUU — so **implicit
  registration sets** (fan-out to associated IMPUs) and **GRUU targeting**
  are available only through the API's `associated=`/`gruu=` parameters, not
  from a real SIP REGISTER.
- **Contact sanitization** (`contact_normalize_safe()`, a post-merge security
  fix): strips a SIP-ingested name-addr (`"" <sip:user@host>`) to its bare
  `addr-spec`, enforces a `sip:`/`sips:`/`tel:` scheme, and rejects any
  FreeSWITCH dial-string metacharacter (`, | { } [ ] < > \ ' "` + whitespace)
  — applied at every store choke point so neither a hostile REGISTER nor a
  hostile API call can inject an extra originate leg. Rejected contacts are
  dropped (`MM_REG reject ... reason=unsafe`), never stored.
- **Multi-device parallel forking** (`mm_services_route`): on the primary
  (undiverted) terminating attempt, if the served IMPU has ≥1 live
  registered contact, a native multi-target `switch_ivr_originate` dial-string
  (comma-separated `sofia/gateway/<scscf>/<contact-or-gruu>` entries, GRUU
  preferred) races all of them — first answer wins, FreeSWITCH natively
  `CANCEL`s the rest with `Reason: SIP;cause=200;text="Call completed
  elsewhere"` (confirmed via the `LOSE_RACE` path — no extra channel var
  needed). An IMPU with `MM_REG_UNKNOWN` reachability keeps the single-target
  fast path unchanged.
- **Active-dialog counter** (`mmtel:dlg:<impu>`, `INCR` at call setup /
  `DECR` at `CHANNEL_HANGUP_COMPLETE`, self-healing via `dialog-count-ttl`)
  backs the CW "true busy" gate ([§3.7](#37-call-waiting-cw)).
- **MWI targeting** ([§3.9](#39-mwi--message-waiting-indication)) prefers the
  registered contact/GRUU, falling back to the bare IMPU.

**Config** (`<registration>` in `mmtel.conf`):

```xml
<registration>
  <param name="reg-default-expires" value="3600"/>   <!-- used when REGISTER omits Expires -->
  <param name="dialog-count-ttl"    value="14400"/>  <!-- self-heal ceiling for a missed decrement -->
</registration>
```

**API:** `mmtel register <impu> contact=<uri> [expires=N gruu=<uri> q=<0..1>
call-id=<id> associated=impu,impu]`, `mmtel unregister <impu>
[contact=<uri>]`, `mmtel reg <impu>` (status dump).

**Accepted limitations:** the REGISTER read-modify-write is not atomic across
concurrent re-REGISTERs for the same IMPU; implicit-set fan-out is a
per-IMPU `SETEX` loop, not Redis pipelining; P-Associated-URI/GRUU are
API-only (not available from a real SIP REGISTER in this environment).

---

### 3.16 Identity extras: wildcard IMPU, LNP, ENUM

**Spec:** TS 23.228 (wildcard IMPU), number portability / ENUM (carrier-specific).

**Implementation** (`src/mm_resolve.c`, `mm_resolve.h`; wildcard in `mm_profile.c`):
- **Wildcard IMPU**: on an exact Sh profile miss (`3002` + no Redis hit),
  each configured `<wildcard match="regex" impu="canonical-impu">` is tested
  against the served IMPU; the first match adopts that canonical profile
  (e.g. routing every number in an enterprise's DID range to one umbrella
  simservs profile). Exact match always wins over wildcard. The first hit
  costs one extra Sh UDR (for the canonical profile); the served IMPU is
  then alias-cached, so subsequent calls to any number in range skip both
  UDRs.
- **LNP dip** (`mm_resolve_run`): after number-analysis categorization, a
  called number whose category is in `<lnp trigger-categories="...">` is
  looked up in the static `<map e164= rn=>` table, overridable by a Redis key
  `mmtel:lnp:<e164>`. A hit re-triggers number analysis on the routing number
  (RN) so barring/CDIV/route all operate on the ported destination;
  `mmtel_original_callee` retains the dialled DN for CDR correlation.
  Upstream `rn=...;npdi=yes` on the inbound `tel:` URI is honored and
  short-circuits a redundant local dip.
- **ENUM egress** (`mm_resolve_run` + `mm_services.c`): a called number whose
  category is in `<enum trigger-categories="...">` maps (static table or
  Redis `mmtel:enum:<e164>`) to a full SIP URI target
  (`mmtel_enum_target`), used **directly** as the `switch_ivr_originate`
  dial-string target (bypassing the plain E.164 route). The URI passes
  through `uri_safe()` — printable ASCII only, no dial-string
  metacharacters — before use; an unsafe URI is rejected
  (`MM_RESOLVE enum rejected unsafe`) and the call falls through to the
  plain-number route.
- **`mode="external"` seam**: with `<resolve mode="external">` configured,
  both LNP and ENUM log `MM_RESOLVE <lnp|enum> mode=external not-configured`
  and fall through to the local table — the designed integration point for a
  real carrier LNP/DNS-NAPTR backend (`mm_resolve_external` in
  `mm_resolve.c`).

**Config** (`<identity>` in `mmtel.conf`):

```xml
<identity>
  <wildcards><wildcard match="^sip:\+91119\d{4}@" impu="sip:enterprise-acme@ims.test"/></wildcards>
  <resolve mode="local">
    <lnp enabled="true" trigger-categories="national">
      <map e164="+919876543210" rn="+911150042042"/>
    </lnp>
    <enum enabled="true" trigger-categories="international">
      <map e164="+16502530000" uri="sip:+16502530000@carrier.example;user=phone"/>
    </enum>
  </resolve>
</identity>
```

**API:** `mmtel resolve <number> [calling|called] [call-source=<cs>]
[pani=<hdr>]` → `mode= lnp rn= npdi= enum uri= hit=<lnp|enum|both|none>`.

**Accepted limitations:** local tables only (the `mode="external"` backend is
a stub); wildcard list and the LNP/ENUM static maps are linear-scanned
(acceptable at O(10)–O(64) entries, a candidate for a prefix trie/binary
search if they grow to hundreds).

---

### 3.17 Emergency sessions & MPS

**Spec:** TS 23.167 (E911/eCall), RFC 4412 (Resource-Priority), Rel-18 CR 0150
(MPS charging-supervision treatment).

**Implementation** (`src/mm_emerg.c`, `mm_emerg.h`; charging exemption in
`mm_charging.c`):
- **Classification** (`mm_emerg_classify`), three signals in strict
  precedence order:
  1. **Service URN** — R-URI/To contains `urn:service:sos` (or a subtype,
     e.g. `urn:service:sos.ecall`). Highest precedence.
  2. **Config number list** — the dialled number (post-analysis) matches a
     configured `<emergency><number>`.
  3. **Upstream E-CSCF marker** — a configurable channel var
     (`upstream-marker-var`, default `sip_h_P-Emergency`) is present. Lowest
     precedence — trusts an upstream E-CSCF that already authorized the
     emergency origin.
  Any hit sets `mmtel_emergency=<sos|sos.ecall|...>`. **MPS** is detected
  independently: a whitelisted `Resource-Priority` namespace sets
  `mmtel_mps=<namespace>.<priority>`. **Emergency wins** when both fire
  (un-charged treatment takes precedence).
- **Pipeline effects**: emergency bypasses barring/ACR unconditionally and
  skips Ro entirely (`MM_CHARGING skipped reason=emergency` — no CCR-I is
  ever sent). MPS bypasses barring only if `bypass-barring="true"`, and is
  charged normally *unless* `bypass-charging-deny="true"` exempts it from an
  OCS-unreachable/CCR-fail deny ([§3.11](#311-ro-online-charging)) — but never
  from an explicit `4012`.
- **Egress**: the classifier's own sanitized `mmtel_mps` value (never the
  raw inbound header — a trust-boundary decision, since a raw
  `Resource-Priority` is caller-influenceable and could carry dial-string
  metacharacters) is passed through as `sip_h_Resource-Priority` on the
  egress originate for MPS calls.

**Config** (`<emergency>` + `<priority>` in `mmtel.conf`):

```xml
<emergency service-urn-prefix="urn:service:sos"
           upstream-marker-var="sip_h_P-Emergency" charge="false">
  <number>112</number><number>911</number>
</emergency>
<priority bypass-barring="true" bypass-charging-deny="true">
  <namespace name="wps"/><namespace name="ets"/>
</priority>
```

**API:** `mmtel emerg <urn|number|marker-value> [rp=<namespace>]` →
`class=<emergency|mps|none> subtype=... ns=... priority=...`.

**Flowchart:**

```mermaid
flowchart TD
    A([classify inbound call]) --> B{"Request-URI/To\ncontains urn:service:sos*?"}
    B -- yes --> C[class=emergency, subtype=URN suffix]
    B -- no --> D{"dialled number in\nconfig <numbers>?"}
    D -- yes --> C
    D -- no --> E{"upstream-marker-var\npresent?"}
    E -- yes --> C
    E -- no --> F{"whitelisted\nResource-Priority ns?"}
    F -- yes --> G[class=mps, ns=namespace]
    F -- no --> H[class=none]
    C --> I["mmtel_emergency=<subtype>\nbypass barring; skip Ro\n(no CCR-I at all)"]
    G --> J{"bypass-barring?"}
    J -- yes --> K[bypass barring]
    J -- no --> L[normal barring]
    K --> M["mmtel_mps=<ns>.<prio>\nnormal Ro charging\n(bypass-charging-deny\nexempts deny-path only)"]
    L --> M
```

**Accepted limitations:** no active-call preemption (marking + bypass +
expedited routing only — no teardown of existing calls to free capacity);
"front of queue" is degraded to a `Resource-Priority` header passthrough
(FreeSWITCH doesn't reorder pending sessions); the AS trusts the upstream
E-CSCF/S-CSCF for RFC 4412 authorization — a spoofed but whitelisted
`Resource-Priority` still gets billed unless it also carries a genuine
emergency signal.

---

### 3.18 STIR/SHAKEN

**Spec:** RFC 8224/8225/8588, ATIS-1000074 (SHAKEN).

**Implementation** (`src/mm_stir.c`, `mm_stir.h`):
- **STI-AS (originating sign)** — `mm_stir_sign()`: on every originating call
  with a known caller TN, builds an ES256 SHAKEN PASSporT (DER-encodes the
  ECDSA R‖S components, base64url-encodes all three JWS segments), signed
  with the configured EC P-256 private key; the resulting `Identity` header
  is pre-armed on the egress originate (`mmtel_identity` channel var, folded
  into the dial-string alongside the OIR/Resource-Priority fragments).
  Attestation level (`A`|`B`|`C`) is config-driven, not derived from
  subscriber relationship (accepted limitation — the operator is trusted to
  set it correctly).
- **STI-VS (terminating verify)** — `mm_stir_verify()`: on every terminating
  call, parses the inbound `Identity` header, resolves the signing cert via
  the cert-resolve seam, validates the EC signature (`EVP_DigestVerify`),
  and checks TN binding. Result is stamped as `mmtel_verstat` =
  `passed`|`failed`|`no-tn-validation` — **verstat never blocks a call**; every
  failure path (parse error, cert-fetch failure, signature mismatch) is
  fail-open.
- **Cert resolution** (`mm_stir_cert_resolve`): Redis DER cache
  (`mmtel:stir:cert:<x5u>`, TTL from the issuer) → static trust-store chain
  validate (`mode="local"`); `mode="external"` is a stub (`MM_STIR cert
  mode=external not-configured`) for a future live HTTPS x5u fetch
  (`libcurl` is deliberately not yet linked).
- **Spam-analytics reroute** (`mm_stir_spam_check`): before the normal
  term-side CDIV/barring logic, a Redis lookup
  (`mmtel:spam:<caller-e164>`, written by an external analytics feed)
  returns a score; at/above the configured `threshold` the call is rerouted
  to `action="voicemail"` (target URI) or `action="announce"` (plays a clip
  then `480`). **Emergency and MPS calls are exempt** from the spam gate.

**Config** (`<stir>` in `mmtel.conf`):

```xml
<stir mode="local">
  <param name="cert-cache-ttl" value="3600"/>
  <as enabled="true" attest="A" signing-key="/etc/mmtel/stir/leaf.key"
      x5u="https://cert.operator.net/leaf.pem"/>
  <vs enabled="true" trust-store="/etc/mmtel/stir/ca_dir" iat-freshness="60">
    <cert x5u="https://cert.operator.net/leaf.pem" file="/etc/mmtel/stir/leaf.pem"/>
  </vs>
  <spam threshold="75" action="voicemail" target="sip:vm@ims.test"/>
</stir>
```

**API:** `mmtel stir sign <orig-tn> <dest-tn>` (returns the full `Identity`
header), `mmtel stir verify <identity-header> <dest-tn>` (returns `verstat=`).
`mmtel status` `stir:` line: `mode= as=on/off/<attest> vs=on/off certs=<n>
spam=<action>/<threshold> hits=sign/<n> pass/<n> fail/<n> spam/<n>`.

**Enabling change:** links `-lcrypto` (OpenSSL EC/ECDSA) in the Makefile.

**Accepted limitations:** live HTTPS x5u fetch is a stub; `verstat` is a
channel variable + log marker only — it is **not yet** injected into the
terminating UE's `P-Asserted-Identity` (deliberately deferred to avoid a
privacy regression with SP1's OIR / SP3's TIR, which already own that
header).

---

### 3.19 Roaming: LBO / TRF

**Spec:** TS 23.401/24.229 roaming architecture (LBO/TRF); RAVEL is
carrier-specific.

**Implementation** (`src/mm_roam.c`, `mm_roam.h`):
- **Classification** (`mm_roam_classify`): reads `mmtel_vplmn` (test/dialplan
  injection seam) or `sip_h_P-Visited-Network-Id` from the inbound INVITE,
  matches it against the `<visited match="..." policy="lbo|trf" route="..."
  anchor="true">` table (`*` = catch-all), first match wins. A subscriber
  whose profile carries `roaming-allowed="false"` (`roaming_suppressed`) is
  always forced to `home`, table notwithstanding. No `<roaming>` block at
  all ⇒ the classifier **early-returns `home` before any observable
  side-effect** — fully inert, byte-identical to a pre-SP9 deployment (a
  post-merge fix; the initial version logged/set vars on every call even
  unconfigured).
- **LBO** (Local Breakout): the visited network's own gateway breaks out
  media locally; `mm_services_route` uses `roam.route` as the egress target
  instead of the home `scscf-gateway`.
- **TRF** (Transit Routing Function): same egress substitution, but
  `anchor="true"` on the matched `<visited>` entry ORs into the anchor
  decision (`mm_anchor_needs() || roam.needs_anchor`) — TRF requires a full
  media anchor for the bearer break-out, unlike LBO which stays on the
  signaling-only bypass path.
- **`mode="external"`** seam: logs `MM_ROAM mode=external not-configured`
  and falls through to the local `<visited>` table — the integration point
  for a live RAVEL/AS query.

**Config** (`<roaming>` in `mmtel.conf`):

```xml
<roaming mode="local" home-network-id="ims.homeplmn.example" default-policy="home">
  <visited match="visitedplmn-a.example" policy="lbo" route="sofia/gateway/vplmn-a-brk/"/>
  <visited match="visitedplmn-b.example" policy="trf" route="sofia/gateway/vplmn-b-trf/" anchor="true"/>
</roaming>
```

**API:** `mmtel roam <visited-network-id> [suppress=1]` →
`policy= vplmn= route= anchor= mode=`. `mmtel status` `roaming:` line:
`mode= home= default= partners=<n> hits=lbo/<n> trf/<n> home/<n>`.

**Accepted limitations:** the AS marks and routes but cannot force the VPLMN
to actually perform bearer-layer break-out; `home-network-id` is parsed and
reported only (no P-Access-Network-Info cross-check yet);
`mode="external"` RAVEL query is a stub.

---

### 3.20 Lawful Interception (X1/X2/X3)

**Spec:** TS 33.107 / TS 33.108 (LI), ETSI TS 102 232 (delivery encodings —
out of scope here).

**Implementation** (`src/mm_li.c`, `mm_li.h`):
- **X1 (administration)** — warrants are **dynamic runtime state in Redis**
  (`mmtel:li:<canonical-impu>`, JSON `{liid,scope,x2,x3,added}`, no TTL —
  cluster-visible so any node intercepts the target regardless of which node
  the call lands on), **never config**. Provisioned via `mmtel li
  add|remove|list` (list is **admin-gated**: refused unless invoked as
  `mmtel li list admin` — documented as a marker only, since an in-module
  command carries no caller identity; real access control is an external
  FreeSWITCH event-socket/API ACL).
- **Silent per-call check** (`mm_li_check`): one Redis GET on the served IMPU
  and, for a terminating call, the peer/caller IMPU too (intercepts the
  target whether calling or called) — run right after served-IMPU resolve
  and the emergency classify, before profile fetch. A miss is the
  zero-cost common path; **Redis down fails open** (no interception, call
  unaffected).
- **X2 (IRI)** — on a hit, `mm_li_iri`/`mm_li_iri_ch` emit signaling-metadata
  records at `setup` (pipeline), `answer`/`teardown`
  (`CHANNEL_ANSWER`/`HANGUP_COMPLETE` event binds), and at supplementary-
  service decision points (`supp-service:cdiv|cw|barring`, emitted beside
  the CDIV/CW/barring code in `mm_services.c` — the barring emit is gated
  `!dry_run` so a probe call never IRIs). `mode="local"` appends
  plain-text records to `<iri-sink>`; `mode="external"` logs a seam marker
  and falls through so nothing is lost.
- **X3 (CC)** — an `iri+cc`-scope warrant ORs into the anchor decision (a
  `cc` target's calls always take the full-media anchored path — an
  unavoidable cost of content replication on a bypass-media AS) and
  `mm_li_cc_attach()` forks the media via `switch_ivr_record_session` to
  `<cc-sink>/<liid>-<uuid>.wav`.
- **No-alerting by construction**: the *only* SIP-visible effect of an
  `iri`-only warrant is nothing at all; the only effect of `iri+cc` is that
  the call is media-anchored. No new SIP header, no announcement, no
  charging change, no `verstat`/`Privacy` change. The single internal state
  var (`mmtel_li_liid`) deliberately has no `sip_h_` prefix (never reaches
  the wire); all `MM_LI` log markers are **DEBUG**-level and never log a
  target identity — `mmtel status`'s `li:` line reports **counts only**.

**Config** (`<lawful-intercept>` in `mmtel.conf` — absent ⇒ fully inert, no
Redis lookup even attempted):

```xml
<lawful-intercept mode="local">
  <param name="iri-sink" value="/var/lib/mmtel/li/iri"/>
  <param name="cc-sink" value="/var/lib/mmtel/li/cc"/>
  <endpoint name="lig-1" x2="sip:x2@lig.secure.example" x3="sip:x3@lig.secure.example"/>
</lawful-intercept>
```

**API:** `mmtel li add <impu> liid=<id> scope=iri|iri+cc [x2=<ref> x3=<ref>]`,
`mmtel li remove <impu>`, `mmtel li list admin`.

**Accepted limitations:** real X1/X2/X3 wire transport (ETSI/3GPP encodings,
IPsec tunnel to a real LIG) is the `mode="external"` seam — `local` mode
proves the interception *logic* against sinks, not real delivery; a `cc`
intercept survives only on the node carrying the anchored call.

---

### 3.21 IM-SSF legacy IN/CAMEL hook

**Spec:** `mmtel.md` §15 (IP Multimedia Service Switching Function).

**Implementation** (`src/mm_imssf.c`, `mm_imssf.h`): a **notification-only**
overlay — no SS7/SIGTRAN/CAMEL stack is linked into `mod_mmtel` at all,
matching the §15 "keep it out of the module" mandate. A separate sidecar
process binds the reserved custom event `mmtel::imssf` (via
`switch_event_bind` or an ESL subscription) and translates it to
MAP/CAP/INAP over its own SIGTRAN stack.
- **Four Trigger-Detection-Points**, each independently armed by
  `<trigger dp="...">`: `setup` (CAMEL DP2 analogue — fires pre-route, inside
  `mmtel_inbound_function`, before `mm_services_route`), `answer` (DP7) and
  `disconnect` (DP9) (event-bus, reading `variable_mmtel_*` headers off
  `CHANNEL_ANSWER`/`HANGUP_COMPLETE` — no live session needed),
  and `ss` (supplementary-service invocation, fired at the same decision
  points as the LI supp-service IRI: CDIV, CW, barring, ECT).
- **Per-subscriber gate**: `require-subscription="true"` fires DPs only for
  subscribers whose simservs profile carries an active
  `<camel-subscription-info active="true"><service-key>101</service-key>`;
  the opaque `service-key` rides the event so the sidecar can route to the
  right legacy SCP logic.
- **The event payload**: `imssf-dp`, `imssf-served-impu`, `imssf-caller`,
  `imssf-callee`, `imssf-category`, `imssf-direction`, `imssf-ro-session-id`
  (Ro correlation ID — present from `answer` onward, legitimately empty at
  `setup` since CCR-I hasn't fired yet), `imssf-service-key`,
  `imssf-detail`, `imssf-timestamp`.
- **Fire-and-forget by construction**: `mm_imssf_fire`/`imssf_emit` return
  `void`; every failure path (event-create failure, event-fire failure) logs
  at DEBUG and returns — a fire failure can never affect the call. At-least-
  once, best-effort delivery over the FreeSWITCH event bus (a down sidecar
  simply misses events; no persistence/replay).

**Config** (`<im-ssf>` in `mmtel.conf` — absent ⇒ fully inert):

```xml
<im-ssf enabled="true">
  <trigger dp="setup"/><trigger dp="answer"/>
  <trigger dp="disconnect"/><trigger dp="ss"/>
  <param name="require-subscription" value="false"/>
</im-ssf>
```

**API:** `mmtel imssf test <impu> [dp=setup|answer|disconnect|ss]` — fires +
logs one synthetic event against the running config without placing a call
(does not bump the operator `hits` counters). `mmtel status` `imssf:` line:
`enabled= armed=setup/0|1,answer/...,disconnect/...,ss/...
require-subscription= hits=s/<n>,a/<n>,d/<n>,ss/<n>`.

**Accepted limitations:** notification only — no synchronous CAMEL
prepaid control (Apply-Charging/Release from an SCP) is implemented; the
sidecar owns all SS7 encoding/connectivity; no feedback path (a
compromised sidecar can't influence routing — this is a deliberate safety
property).

---

### 3.22 ICS: T-ADS + I2/Gm CS-origination

**Spec:** TS 23.292 (ICS — IMS Centralized Services).

**Implementation** (`src/mm_ics.c`, `mm_ics.h` — the smallest feature unit in
the codebase, two pure functions plus a session wrapper):
- **T-ADS** (Terminating Access Domain Selection, `mm_ics_tads_decide` /
  `mm_ics_tads_apply`): a pure decision — if no `cs-gateway` is configured,
  or the served subscriber's registration reachability is
  `MM_REG_REGISTERED`, stay on the PS/IMS domain; otherwise (unreachable or
  fully unknown) route to the CS domain. Runs on **every** terminating call
  (even a PS-domain outcome) so the `MM_TADS`/counters cover every call, but
  only sets `mmtel_tads_domain=cs` + `mmtel_tads_gateway` on a CS verdict.
  In `mm_services_route`, a live `mmtel_tads_gateway` **beats CFNRc** — a
  real CS breakout (Request-URI rewritten to the served user's raw E.164,
  routed via `sofia/gateway/<cs-gateway>/<e164>`) is preferred over voicemail
  diversion. Leaving `cs-gateway` unset disables T-ADS entirely
  (byte-for-byte pre-ICS behavior — CFNRc/`480` unchanged).
- **I2/Gm CS-origination recognition** (`mm_ics_i2_check`): compares the
  inbound leg's `sofia_profile_name` channel var against the configured
  `msc-server-trunk` — a match means this INVITE arrived from a trusted
  MSC-Server acting as the CS-origination gateway (TS 23.292 §6.3: the call
  is signaling-only on this leg, no local media exists for mod_mmtel to
  anchor at all). Sets `mmtel_i2_origination=1`, which:
  - Unconditionally **suppresses every anchor trigger** for this call (not
    just `mm_anchor_needs()` — SRVCC/TIR/TIP/ECT/PRBT/ringback all no-op on
    an I2 leg, since there is no local media to touch).
  - Narrows ECT (`mm_transfer_on_refer`) to a rights/barring-check + CCR-U
    only, since there's no anchor leg for the AS to actively move.
  - **Accepted limitation**: LI content-of-communication (X3) is
    unavailable for I2-originated calls — only IRI (X2, signaling metadata)
    is possible, even under an active `iri+cc` warrant, because there is no
    local media to fork.

**Config** (`<ics>` block + top-level `cs-gateway` setting):

```xml
<settings>
  <param name="cs-gateway" value="cs-breakout-gw"/>   <!-- enables T-ADS; unset = disabled -->
</settings>
<ics>
  <param name="msc-server-trunk" value="i2-msc"/>     <!-- trusted sofia profile for I2 traffic -->
</ics>
```

**API:** `mmtel status` `ics:` line: `cs-gateway=<gw|-> msc-server-trunk=<name|->
hits=tads-cs/<n>,tads-ps/<n>,i2/<n>`.

**Flowchart (T-ADS decision):**

```mermaid
flowchart TD
    A(["terminating call,\nreachability known"]) --> B{cs-gateway configured?}
    B -- no --> C[domain=PS\n(T-ADS disabled)]
    B -- yes --> D{reachability ==\nREGISTERED?}
    D -- yes --> C
    D -- no --> E["domain=CS\nmmtel_tads_gateway=<cs-gateway>"]
    C --> F{"cfnrc_active &&\nunreachable?"}
    F -- yes --> G[CDIV to CFNRc target]
    F -- no --> H{unreachable?}
    H -- yes --> I[announce 'unavailable' + 480]
    H -- no --> J[normal route]
    E --> K["dial raw E.164 via\nsofia/gateway/<cs-gateway>/<e164>\n(beats CFNRc)"]
```

---

### 3.23 HA clustering + geo-redundancy/DR

**Spec:** operator-mandatory carrier HA (`mmtel.md` §8, §16).

**Implementation** (`src/mm_redis.c`, `mm_redis.h`; `mm_crc16.c` for slot
hashing): when `redis-cluster="false"` or `<ha>` is absent, the module runs
a single-endpoint pooled `hiredis` client (mutex-guarded, non-fatal when
down — every read/write degrades to a "not found"/no-op, not a crash) —
byte-identical to the SP1 baseline. When `redis-cluster="true"`:
- Each key is hashed to a Redis Cluster slot via CRC16 (`mm_crc16.c`),
  routed to the owning master (seeded from `<primary><node>` entries, full
  topology learned from `CLUSTER SLOTS`), and `MOVED`/`ASK` redirects are
  followed (bounded retry cap).
- **Failover** (primary → DR): `failover-threshold` consecutive hard primary
  failures rebuild the node table + slot map from the `<dr>` seeds
  (`active-dc=dr`, `MM_HA failover` logged); the operation that tripped the
  switch retries once against DR.
- **Fail-back** (DR → primary): `mmtel ha probe` (or the
  `failback-probe-secs` cadence) re-probes the primary; if it answers,
  `active-dc=primary` and `MM_HA failback` logs once.
- **Fail-open** (both clusters down): cluster ops return NULL — exactly the
  SP1 "Redis down" contract, so the pipeline degrades to the
  direct/UDR-fallback path and calls still complete.
- Cross-DC data consistency for state that *is* in Redis (profiles,
  registration, anchor owner-pointers, charging quota) relies on
  ops-configured Redis replication between the two clusters — mod_mmtel does
  not replicate itself.

**Config** (`<ha>` in `mmtel.conf`, before `<settings>` — absent or
`redis-cluster="false"` ⇒ single-endpoint, unchanged):

```xml
<ha redis-cluster="true" failover-threshold="2" failback-probe-secs="5">
  <primary>
    <node host="10.0.0.1" port="7000"/><node host="10.0.0.2" port="7000"/><node host="10.0.0.3" port="7000"/>
  </primary>
  <dr>
    <node host="10.1.0.1" port="7000"/><node host="10.1.0.2" port="7000"/><node host="10.1.0.3" port="7000"/>
  </dr>
</ha>
```

**API:** `mmtel ha probe` (forces a primary re-probe, fails back if it
answers). `mmtel status` `ha:` line: `cluster=on active-dc=primary|dr
nodes-reachable=<n> slot-coverage=<n>/16384 failovers=<n>`.

**Accepted limitation:** in-flight anchored calls (node-local
dialog/media/anchor-table state) drop on a hard node/DC failover —
persistent state (profiles, reg-state, quota, anchor *owner-pointer*)
survives via Redis, but there is no mid-call dialog reconstruction. See
[§4.16](#416-ha-failoverfail-back-state-machine) for the state-machine
diagram.

---

### 3.24 External policy hooks

**Spec:** `docs/superpowers/specs/2026-08-15-mmtel-external-policy-hook-design.md`.

**Implementation** (`src/mm_hook.c`/`.h` — driver, curl pool, breaker wiring,
worker pool, channel application; `src/mm_hook_plan.c`/`.h` — pure plan model
and validation, FreeSWITCH-free and JSON-free so it tests standalone;
`src/mm_hook_json.c`/`.h` — cJSON request/response marshalling;
`src/mm_hook_breaker.c`/`.h` — the circuit breaker): lets vendor-specific
policy (Huawei Sh/UDA XML extensions the module never parses — see
[HSS_UDA_MMTEL_XML.md](HSS_UDA_MMTEL_XML.md) §7) be evaluated by an external
HTTP handler that returns a structured action plan.

**Five hook points**, three synchronous (can gate the call) and two
event-bound (cannot):

| Point | Pipeline position (§2 numbering) | Character | `user_data` present? |
|---|---|---|---|
| `ON_INVITE` | After the served IMPU and LI check, before the Sh fetch | Synchronous | No — the Sh dip has not happened yet |
| `PRE_ROUTING` | After number analysis/ENUM/roaming/STIR verstat/spam, before the barring verdict | Synchronous, the primary integration point | Yes |
| `PRE_ANSWER` | Immediately before `mm_services_route()` bridges | Synchronous, last hand-off moment | Yes |
| `ON_RESPONSE` | `CHANNEL_PROGRESS` event (18x) + the existing `CHANNEL_HANGUP_COMPLETE` bind (final non-2xx) | Async, event-bound | Yes |
| `POST_DIAL` | Alongside `CHANNEL_HANGUP_COMPLETE`, after teardown | Async, event-bound, fire-and-forget | Yes |

**`PRE_ANSWER` is not a pre-200-OK gate.** This is the detail most likely to
be misread: FreeSWITCH event handlers are notifications, not interceptors —
once the far leg is bridged, mod_mmtel cannot hold its own SIP response.
`PRE_ANSWER` is the *last synchronous moment before hand-off*, not a way to
intercept the callee's answer. The name is kept for contract familiarity;
this is the correction to read before assuming otherwise.

**Action catalogue.** Call control (terminal): `CONTINUE`, `DROP`, `REJECT`
(code 400–699), `FORWARD` (sets `mmtel_hook_forward`, which `mm_services_route()`
prefers over its own CDIV target), `REDIRECT` (302 default), `PLAY_MEDIA_THEN_CONTINUE`.
Header mutation (non-terminal): `ADD_HEADER`/`MODIFY_HEADER`/`REMOVE_HEADER`,
mapped onto the same `sip_h_<name>`/`sip_rh_<name>` idiom `mm_services.c`
already uses, so hook-set headers behave identically to ones the pipeline
sets itself; `MODIFY_HEADER` supports a literal `value` or a `regex`+`replace`
pair against PCRE. Channel variables (non-terminal): `SET_VARIABLE` (A-leg
only) and `EXPORT_VARIABLE` (survives the bridge into the B-leg and the CDR).
`ADD_BODY_PART` (non-terminal) attaches a MIME part to the outbound INVITE by
pushing a stacked `sip_multipart` channel variable (`"<content-type>:<body>"`),
FreeSWITCH's real multipart-INVITE mechanism (`sofia_media_get_multipart()`).
`MODIFY_SDP` (non-terminal) is
**not** an SDP rewrite: `bypass_media=true` means mod_mmtel does not own the
SDP. It requests a media tap by sink token, which forces the full-media anchor
(the same trigger an `iri+cc` intercept warrant uses) and records to
`<media-sink-dir>/<token>-<uuid>.wav`; with no `media-sink-dir` configured the
tap logs a gap and the call is unaffected. `ADD_BODY_PART` is legal at
`ON_INVITE`, `PRE_ROUTING`, and `PRE_ANSWER` — FreeSWITCH supports multipart on
the outbound INVITE only, and all three synchronous points precede that
INVITE being built. `MODIFY_SDP` is legal only at `ON_INVITE` and
`PRE_ROUTING`, because the anchor decision it depends on is taken once,
immediately after `PRE_ROUTING`, and by `PRE_ANSWER` that window has already
closed.

**Single-terminal-action rule.** Actions execute strictly in array order;
mod_mmtel never reorders or deduplicates. Exactly one terminal action may
appear, and it ends the plan — actions after it are logged and ignored. An
absent terminal action means implicit `CONTINUE` (a telemetry-only plan needs
no boilerplate). A **second** terminal action makes the whole plan malformed.

**Validate-then-execute — and its explicit limit.** The entire plan is
parsed and validated (`mm_hook_plan_validate()`) before any action runs; one
malformed action means **zero** actions apply and the fail-policy engages.
This is *not* a rollback guarantee once execution begins: a
`switch_channel_set_variable` failure mid-plan is logged and the plan
continues rather than unwinding earlier actions. "Atomic" here means
all-or-nothing *validation*, not distributed-transaction semantics — nothing
in this design promises to undo a header already written.

**Fail policy** is per hook point (`cfg_hook.fail_policy`). `FAIL_OPEN`
(default) proceeds as if no plan were returned; `FAIL_CLOSED` rejects with
`fail_code` (default 500). Mirrors the existing `on-hss-failure`/
`on-ocs-failure` shape.

**Circuit breaker** (`mm_hook_breaker.c`), one instance per hook point so a
broken handler at one point doesn't trip the others: after
`breaker_threshold` consecutive failures (default 5) the breaker opens and
hooks are skipped entirely — fail-policy applied directly, no network call —
for `breaker_cooldown_secs` (default 30), after which a single probe request
either re-closes it or restarts the cooldown. Without this, a hung handler
makes every call pay the full `timeout_ms`.

**Security boundaries** (design spec §9 — the handler is a network peer and
its response is untrusted input):

- **Header injection.** Names are validated against RFC 3261 `token`
  grammar; values are rejected if they contain CR or LF — a handler cannot
  inject a whole header block through one value.
- **Response size.** Hard-capped in the curl write callback
  (`max_response_bytes`).
- **Channel-variable namespace.** Keys colliding with `mmtel_*` are rejected
  unless prefixed `mmtel_hook_*`, so a handler cannot overwrite
  `mmtel_served_impu` or similar pipeline state.
- **SSRF.** `url` is operator-configured in the database, never derived from
  call or profile content.
- **Outbound PII.** `header_allowlist` defaults to four headers, not every
  header on the channel; the raw XML necessarily carries subscriber data, so
  the hook channel must be treated as carrying PII and secured accordingly
  (TLS, network segmentation).
- **`FORWARD`/`REDIRECT` targets** reach the dialplan — a compromised
  handler can redirect calls. Inherent to the feature; the endpoint must be
  operator-controlled and network-restricted.

**Config** (`cfg_hook` table + `hook` module scalars — DB-only, no XML
equivalent):

```sql
INSERT INTO cfg_hook (point, enabled, driver, url, vendor, timeout_ms,
                       connect_timeout_ms, fail_policy, fail_code,
                       header_allowlist, breaker_threshold,
                       breaker_cooldown_secs, max_response_bytes) VALUES
  ('PRE_ROUTING', 1, 'http', 'http://127.0.0.1:8088/hook', 'HUAWEI',
   50, 20, 'open', 500, 'From,To,P-Asserted-Identity,Privacy', 5, 30, 65536);
```

Full parameter reference: [CONFIGURATION.md §2.15](CONFIGURATION.md#215-hook--external-policy-hook).
With no `cfg_hook` rows enabled, the feature is fully inert.

**API:** `mmtel hook test <point>` issues a synthetic request (fixed minimal
`call_context`, not derived from a live call) against the configured
endpoint and prints the request, the raw response, and the parsed plan — it
calls the driver directly, bypassing the breaker and the live counters so a
manual diagnostic never perturbs `mmtel status`. `mmtel status` gains a
`hook:` block, per point: `enabled`, `driver`, `breaker=closed|open|half-open`,
`trips`, `calls`, `fail`, `timeout`, `rejected`, and `avg_ms`/`max_ms`
(average is over successful calls only, excluding timeouts, so it reflects
the warm-path latency the config note above describes) — plus pool-wide
`queued`/`dropped` counters for the async worker pool.

**Accepted limitations:** reference handlers (Go/Python, under
`contrib/hook-handlers/`) are a separate follow-on plan, written after this
one landed — this plan delivers the C-side engine and the JSON contract
only. `tests/peer/hook_peer.py` is a canned-response stub for integration
testing, not a starting point for a reference handler: it deliberately does
no XML parsing. `breaker_threshold`, `breaker_cooldown_secs`, `pool-size`,
and `worker-threads` are read once at module load and are not retuned by a
live `mmtel reload` — see [CONFIGURATION.md
§2.15](CONFIGURATION.md#215-hook--external-policy-hook). In practice,
`POST_DIAL`'s async job frequently finds the channel already torn down by
the time a worker thread processes it (a normal race, not an error — see
the `MM_HOOK point=POST_DIAL worker: channel ... already gone, dropping`
log) and no-ops without ever contacting the handler; operators relying on `POST_DIAL` for
reliable post-call notification should be aware most invocations will not
actually fire.

---

## 4. Call-scenario flow diagrams

### 4.1 Originating call (allowed)

```mermaid
sequenceDiagram
    participant UE as Originating UE
    participant KAM as Kamailio S-CSCF
    participant MM as mod_mmtel
    participant DIA as mod_diameter
    participant CALLEE as Callee

    UE->>KAM: INVITE
    KAM->>MM: INVITE (ISC, direction=orig)
    MM->>MM: served IMPU = PAI
    MM->>DIA: Sh UDR (or Redis cache hit)
    DIA-->>MM: simservs profile
    MM->>MM: number analysis (caller+callee)
    MM->>MM: barring/ACR check -> allow
    MM->>DIA: STI-AS sign (mm_stir_sign, local)
    MM->>DIA: Ro CCR-Initial
    DIA-->>MM: grant
    MM->>KAM: INVITE (bypass_media, Identity header, egress)
    KAM->>CALLEE: INVITE
    CALLEE-->>KAM: 200 OK
    KAM-->>MM: 200 OK
    MM-->>KAM: 200 OK (bypass)
    KAM-->>UE: 200 OK
    Note over UE,CALLEE: media flows end-to-end (bypass_media)
    UE->>KAM: BYE
    KAM->>MM: BYE / CHANNEL_HANGUP_COMPLETE
    MM->>DIA: Ro CCR-Terminate (event-driven)
```

### 4.2 Terminating call with CDIV chain

The routing-loop internals of `mm_services_route` (see [§3.5](#35-cdiv--communication-diversion),
[§3.11](#311-ro-online-charging)):

```mermaid
flowchart TD
    A(["mm_services_route entry\n(barring/OIR/anchor already decided)"]) --> B["set bypass_media/proxy_media\nhangup_after_bridge=true"]
    B --> C["mm_charging_start(): CCR-I"]
    C --> D{granted?}
    D -- no --> D1[hangup 603] --> ZEND1(["return"])
    D -- yes --> E["mm_media_arm_ringback()\n(RBT/PRBT)"]
    E --> F{"term && cfu_active?"}
    F -- yes --> F1["mm_divert(302):\nre-analyse target,\nHistory-Info, diversions++"]
    F1 --> G
    F -- no --> G{"term: T-ADS decision\n(mm_ics_tads_apply)"}
    G --> H{"reach==UNREACHABLE\n&& no cs-gateway?"}
    H -- yes --> I{cfnrc_active?}
    I -- yes --> I1["mm_divert(404): CFNRc"] --> J
    I -- no --> I2["announce 'unavailable'\n+ CCR-T + hangup 480"] --> ZEND2(["return"])
    H -- no --> J["ROUTING LOOP"]
    J --> K{"term && busy &&\ncw_active?"}
    K -- yes --> K1[arm Alert-Info\ncall-waiting]
    K -- no --> K2{"term && busy &&\n!cw_active && diversions==0?"}
    K2 -- yes --> K3["CCR-T + hangup 486"] --> ZEND3(["return"])
    K2 -- no --> L
    K1 --> L["resolve target:\nENUM URI > LRN+npdi > plain number"]
    L --> M{"term && diversions==0\n&& live registered contacts?"}
    M -- yes --> M1["fork: parallel originate\nto all contacts (GRUU pref)"]
    M -- no --> M2["single target:\nT-ADS gw > roam route > scscf gw"]
    M1 --> N["build dial-string:\nOIR privacy, CW Alert-Info,\nHistory-Info, Resource-Priority,\nIdentity (STIR)"]
    M2 --> N
    N --> O["switch_ivr_originate(timeout=\ncfnr_timer or no-reply-timer)"]
    O --> P{success?}
    P -- yes --> Q["register anchor (if anchored)\nAoC-S, bridge"]
    Q --> ZEND4(["return SUCCESS\n(CCR-T on hangup event)"])
    P -- no, busy --> R{cfb_active && !cw?}
    R -- yes --> R1["mm_divert(486): CFB"] --> J
    R -- no --> S
    P -- no, noanswer --> T{cfnr_active?}
    T -- yes --> T1["mm_divert(408): CFNR"] --> J
    T -- no --> S
    S["announce busy/unavailable\n+ CCR-T (used=0) + hangup"] --> ZEND5(["return FALSE"])
```

### 4.3 Busy callee with Call Waiting

```mermaid
sequenceDiagram
    participant A as Caller
    participant MM as mod_mmtel
    participant B as Callee (on another call)

    A->>MM: INVITE
    MM->>MM: mm_reg_dialog_count(callee) >= 1 -> busy=1
    alt cw_active
        MM->>B: INVITE (sip_h_Alert-Info: call-waiting)
        B-->>MM: 180 Ringing (CW tone locally)
        B-->>MM: 200 OK (callee accepts second call)
        MM-->>A: 200 OK (bridged)
    else not cw_active
        MM-->>A: 486 Busy Here (immediate, no ring attempt)
    end
```

### 4.4 Multi-device parallel forking

```mermaid
sequenceDiagram
    participant A as Caller
    participant MM as mod_mmtel
    participant P as Phone (contact 1)
    participant W as Watch (contact 2)

    A->>MM: INVITE (term)
    MM->>MM: mm_reg_lookup(impu) -> 2 contacts
    par fork to all contacts
        MM->>P: INVITE (sofia/gateway/scscf/phone-contact)
    and
        MM->>W: INVITE (sofia/gateway/scscf/watch-contact)
    end
    W-->>MM: 200 OK (answers first)
    MM->>P: CANCEL (Reason: cause=200 "Call completed elsewhere")
    MM-->>A: 200 OK (bridged to Watch)
```

### 4.5 Forward SRVCC handover (single-session)

```mermaid
sequenceDiagram
    participant UE as UE (VoLTE)
    participant MSC as MSC-Server
    participant MM as mod_mmtel (SCC AS)
    participant REM as Remote party

    Note over UE,REM: Call anchored: access leg (UE<->MM), remote leg (MM<->REM)
    UE->>MSC: measurement report (weak LTE)
    MSC->>MM: INVITE to STN-SR (via Kamailio)
    MM->>MM: R-URI matches stn-sr -> mm_anchor_srvcc()
    MM->>MM: carry_charging(old access -> new CS leg)
    MM->>REM: uuid_bridge(remote, new CS leg)
    MM->>MM: mm_charging_ccr_update("srvcc")
    MM-->>MSC: 200 OK
    MM->>UE: uuid_kill(old PS access leg) / BYE
    Note over UE,REM: voice now via CS/MGW, same Ro session continues
```

### 4.6 Multi-session SRVCC (active + held)

```mermaid
sequenceDiagram
    participant UE as UE
    participant MSC as MSC-Server
    participant MM as mod_mmtel
    participant A as Active-call remote
    participant H as Held-call remote

    Note over UE,H: two anchored slots: slot0=active, slot1=held (call-waiting pair)
    MSC->>MM: INVITE to STN-SR
    MM->>MM: pick_active_held() -> act=slot0, held=slot1
    MM->>A: uuid_bridge(active remote, new CS leg)
    MM->>MM: carry_charging(active) + CCR-U "srvcc"
    MM->>MM: uuid_kill(active old PS access)
    MM->>H: carry_charging(held) + CCR-U "srvcc-held"\n(remote stays parked, not bridged)
    MM->>MM: uuid_kill(held old PS access)
    MM-->>MSC: 200 OK
    Note over UE,H: both slots now point access_uuid at the shared CS leg
    UE->>MM: UNHOLD (toggle on shared CS leg)
    MM->>MM: mm_anchor_on_hold(): shared-leg retrieve detected
    MM->>H: uuid_bridge(held remote, CS leg) — "MM_SRVCC retrieve"
    MM->>A: (active remote parked)
```

### 4.7 Reverse SRVCC (CS→PS)

```mermaid
sequenceDiagram
    participant UE as UE (in CS call)
    participant MSC as MSC-Server / ATCF
    participant MM as mod_mmtel
    participant REM as Remote party

    Note over UE,REM: call anchored on the CS side, PS coverage now available
    MSC->>MM: INVITE to reverse-stn R-URI
    MM->>MM: R-URI matches reverse-stn\n-> mm_anchor_srvcc(dir=CS_TO_PS)
    MM->>MM: carry_charging(old CS access -> new PS leg)
    MM->>REM: uuid_bridge(remote, new PS leg)
    MM->>MM: mm_charging_ccr_update("srvcc"), reverse counter++
    MM-->>MSC: 200 OK
    MM->>UE: uuid_kill(old CS access leg)
    Note over UE,REM: voice now via VoLTE/PS
```

### 4.8 Alerting-phase SRVCC

```mermaid
sequenceDiagram
    participant UE as UE (SRVCC-eligible)
    participant MM as mod_mmtel
    participant CALLEE as Callee
    participant MSC as MSC-Server

    UE->>MM: INVITE (orig, anchor-eligible)
    MM->>CALLEE: originate (b-leg)
    CALLEE-->>MM: 180 Ringing (CHANNEL_PROGRESS)
    MM->>MM: mm_anchor_on_progress():\nregister PROVISIONAL slot (not yet answered)
    Note over UE,CALLEE: still ringing, low-LTE event fires early
    MSC->>MM: INVITE to STN-SR (pre-answer)
    MM->>MM: mm_anchor_srvcc() finds the\nprovisional slot -> swaps it
    MM->>CALLEE: uuid_bridge(remote, new CS leg)
    MM-->>MSC: 200 OK
    CALLEE-->>MM: 200 OK (answers, now on CS leg)
    Note over UE,CALLEE: alerting counter++ (act_prov was set)
```

### 4.9 Emergency SRVCC (EATF)

```mermaid
sequenceDiagram
    participant UE as UE (emergency call, anchored)
    participant EATF as EATF node (this mod_mmtel, eatf=true)
    participant REM as PSAP / remote

    Note over UE,REM: call was anchored with emergency=1 (EATF flag on the slot)
    EATF->>EATF: INVITE to e-stn-sr R-URI
    EATF->>EATF: xfer.emergency=1; try PAI/C-MSISDN\ncorrelation to anchor table
    alt correlation succeeds
        EATF->>EATF: mm_anchor_srvcc() on matched IMPU
    else PAI lacks usable C-MSISDN
        EATF->>EATF: lone_emergency_impu():\nO(n) scan for the one emergency-flagged IMPU
        EATF->>EATF: mm_anchor_srvcc() on that IMPU
    end
    EATF->>REM: uuid_bridge(remote, new CS leg)
    EATF->>EATF: CCR-U "srvcc"; emerg counter++
    EATF-->>EATF: 200 OK; MM_SRVCC eatf logged
```

### 4.10 ECT — blind transfer

```mermaid
sequenceDiagram
    participant XFR as Transferor (anchored)
    participant MM as mod_mmtel
    participant TEE as Transferee (remote leg)
    participant TGT as New target

    XFR->>MM: REFER (Refer-To: target)
    MM->>MM: sofia::transferor fires\nvariable_transfer_destination="blind:target"
    MM->>MM: re-check ect_allowed + barring(target)
    alt allowed
        MM->>TEE: uuid_setvar History-Info (cause=302)
        MM->>TGT: uuid_transfer(remote leg -> sofia/gateway/scscf/target)
        MM->>MM: mm_charging_ccr_update("ect")\n(on the anchor access leg's pinned Session-Id)
        MM->>XFR: uuid_kill (release transferor)
    else barred
        MM->>MM: log MM_ECT reject reason=barred\n(logged only — S-CSCF re-applies barring\non the transfer INVITE in real IMS)
    end
```

### 4.11 ECT — attended transfer

```mermaid
sequenceDiagram
    participant XFR as Transferor (anchored)
    participant MM as mod_mmtel
    participant CONS as Consultation peer
    participant TEE as Original transferee

    XFR->>CONS: consultation call (hold TEE)
    XFR->>MM: REFER with Replaces (att_xfer_destination_peer_uuid=CONS)
    MM->>MM: target = CONS's caller-profile destination_number
    MM->>MM: re-check ect_allowed + barring(target)
    alt allowed
        MM->>TEE: uuid_setvar History-Info (cause=302)
        MM->>MM: uuid_bridge(XFR, CONS)\n(joins transferor's far end to consultation peer)
        MM->>MM: mm_charging_ccr_update("ect-attended")\n(on the anchor access leg)
    else barred
        MM->>MM: log MM_ECT reject reason=barred
    end
```

### 4.12 Emergency call (un-charged, bypass)

```mermaid
sequenceDiagram
    participant UE as UE (SOS)
    participant MM as mod_mmtel
    participant PSAP as PSAP / emergency route

    UE->>MM: INVITE (urn:service:sos)
    MM->>MM: mm_emerg_classify(): class=emergency\n(URN, highest precedence)
    MM->>MM: barring/ACR bypassed unconditionally
    MM->>MM: mm_charging_start(): mmtel_no_charge=1\n-> Ro CCR-I skipped entirely (MM_CHARGING skipped)
    MM->>PSAP: INVITE (Resource-Priority passthrough if present)
    PSAP-->>MM: 200 OK
    MM-->>UE: 200 OK (bypass media)
    Note over UE,PSAP: no CCR-I, no CCR-U, no CCR-T for this call
```

### 4.13 MPS priority call

```mermaid
sequenceDiagram
    participant UE as UE (WPS subscriber)
    participant MM as mod_mmtel
    participant CALLEE as Callee
    participant OCS as OCS

    UE->>MM: INVITE (Resource-Priority: wps.0)
    MM->>MM: mm_emerg_classify(): class=mps, ns=wps
    alt bypass-barring=true
        MM->>MM: barring bypassed
    end
    MM->>OCS: Ro CCR-Initial (charged normally)
    alt OCS unreachable/fails AND bypass-charging-deny=true
        MM->>MM: MPS charging-exempt (synthetic grant, call proceeds)
    else explicit 4012 from reachable OCS
        MM->>MM: deny 603 (NEVER bypassed for MPS)
    end
    MM->>CALLEE: INVITE (sip_h_Resource-Priority: wps.0, sanitized)
```

### 4.14 STIR/SHAKEN sign + verify

```mermaid
sequenceDiagram
    participant A as Originating mod_mmtel node (STI-AS)
    participant KAM as Kamailio
    participant B as Terminating mod_mmtel node (STI-VS)
    participant CALLEE as Callee

    A->>A: mm_stir_sign(caller e164, callee e164)\n-> ES256 PASSporT, mmtel_identity
    A->>KAM: INVITE (Identity: <passport>;info=<x5u>;alg=ES256;ppt=shaken)
    KAM->>B: INVITE (Identity header preserved)
    B->>B: mm_stir_verify(): resolve cert (Redis cache\nor trust-store), validate signature + TN binding
    B->>B: mmtel_verstat=passed|failed|no-tn-validation\n(never blocks the call)
    B->>B: spam gate: Redis mmtel:spam:<caller> vs threshold
    alt score >= threshold (and not emergency/MPS)
        B->>B: reroute to voicemail / announce+480
    else below threshold
        B->>CALLEE: INVITE (normal CDIV/barring pipeline)
    end
```

### 4.15 Lawful intercept silent overlay

```mermaid
sequenceDiagram
    participant UE as Target subscriber
    participant MM as mod_mmtel
    participant SINK as IRI/CC sink (or LIG)
    participant PEER as Other party

    Note over MM: mmtel li add <impu> liid=W1 scope=iri+cc (provisioned earlier, in Redis)
    UE->>MM: INVITE
    MM->>MM: mm_li_check(): Redis GET mmtel:li:<impu> -> hit\n(fail-open if Redis down)
    MM->>MM: mmtel_li_liid=W1 (internal var, never sip_h_)
    MM->>SINK: X2 IRI "setup" (mode=local: append to iri-sink)
    MM->>MM: iri+cc scope ORs into anchor decision -> anchored
    MM->>SINK: X3 media fork (switch_ivr_record_session -> cc-sink/W1-<uuid>.wav)
    MM->>PEER: INVITE (completely unchanged — no new SIP header)
    PEER-->>MM: 200 OK
    MM->>SINK: X2 IRI "answer"
    Note over UE,PEER: call proceeds indistinguishably from a non-warranted call
    UE->>MM: BYE
    MM->>SINK: X2 IRI "teardown"
```

### 4.16 HA failover/fail-back state machine

```mermaid
stateDiagram-v2
    [*] --> Primary
    Primary --> Primary: op succeeds against primary cluster
    Primary --> DR: failover-threshold consecutive\nhard primary failures\n(MM_HA failover; rebuild slot map from <dr> seeds)
    DR --> DR: op succeeds against DR cluster
    DR --> Primary: mmtel ha probe (or failback-probe-secs)\nprimary answers -> MM_HA failback
    DR --> FailOpen: DR also unreachable
    Primary --> FailOpen: primary unreachable,\nno <dr> configured\n(HA-only mode)
    FailOpen --> Primary: primary recovers (probe)
    FailOpen --> DR: DR recovers (probe), primary still down
    FailOpen --> FailOpen: both down — ops return NULL\n(SP1 "redis down" contract: pipeline\ndegrades to direct/UDR path, call still completes)
```

---

## 5. Configuration quick reference

Full parameter-by-parameter reference: [CONFIGURATION.md](CONFIGURATION.md).
The table below maps each `mmtel.conf` top-level element to the feature
section that explains it, and notes whether it is required or opt-in.

Every section's name, parameters, types, and defaults below are unchanged —
only the storage medium moved. By default all of them (`<settings>`'s
non-redis params, `<emergency>`, `<priority>`, `<roaming>`,
`<lawful-intercept>`, `<media>`, `<conference>`, `<identity>`, `<stir>`,
`<im-ssf>`, `<registration>`) are sourced live from the configuration
database; `mmtel.conf` itself carries only the bootstrap stub (`redis-*`
params, the optional `<ha>` block, and the `<config>`/`<number-analysis>`
DSNs). See [§3.2](#32-config-generations--hot-reload) here and
[CONFIGURATION.md §1](CONFIGURATION.md#1-how-configuration-is-loaded) for the
full two-source model.

| Element | Required? | Feature | Section |
|---|---|---|---|
| `<settings>` (`scscf-gateway` mandatory) | **Required** | Core routing, charging policy, SRVCC trigger URIs, node identity | [§3.2](#32-config-generations--hot-reload), [§3.13](#313-srvcc-family) |
| `<ha>` | Opt-in | Redis HA clustering + DR | [§3.23](#323-ha-clustering--geo-redundancydr) |
| `<number-analysis>` | **Required** (pipeline hangs up without it) | Number analysis & routing | [§3.1](#31-number-analysis--routing) |
| `<emergency>` / `<priority>` | Opt-in | Emergency sessions & MPS | [§3.17](#317-emergency-sessions--mps) |
| `<roaming>` | Opt-in | LBO / TRF | [§3.19](#319-roaming-lbo--trf) |
| `<lawful-intercept>` | Opt-in | LI X1/X2/X3 | [§3.20](#320-lawful-interception-x1x2x3) |
| `<media>` | Opt-in (defaults exist) | Announcements, RBT, PRBT | [§3.14](#314-mrfp-media-announcements-rbt-prbt) |
| `<conference>` | Opt-in | Ad-hoc conferencing | [§3.10](#310-conf--ad-hoc-conferencing) |
| `<identity>` | Opt-in | Wildcard IMPU, LNP, ENUM | [§3.16](#316-identity-extras-wildcard-impu-lnp-enum) |
| `<stir>` | Opt-in | STIR/SHAKEN | [§3.18](#318-stirshaken) |
| `<im-ssf>` | Opt-in | Legacy IN/CAMEL hook | [§3.21](#321-im-ssf-legacy-incamel-hook) |
| `<ics>` (+ `cs-gateway` setting) | Opt-in | T-ADS + I2/Gm | [§3.22](#322-ics-t-ads--i2gm-cs-origination) |
| `<registration>` | Opt-in (defaults exist) | Multi-device registration | [§3.15](#315-registration-state--multi-device-forking) |
| `cfg_hook` (DB-only, no XML) | Opt-in, per hook point | External policy hooks | [§3.24](#324-external-policy-hooks) |

Every opt-in element is **inert by presence**: omitting it produces
byte-identical behavior to a build that never implemented that sub-project —
no stray log markers, no extra Redis lookups, no new channel variables. This
was enforced as an explicit acceptance criterion for SP6 onward and verified
by a dedicated `*_inert` test scenario per sub-project (e.g. `roam_inert`,
see [HANDOFF.md SP9](../HANDOFF.md#post-merge-code-review--systematic-debugging-fix-2026-07-19-commit-b35548f)).

A heavily-commented sample of the `mmtel.conf` bootstrap stub is at
[`docs/samples/mmtel.conf.xml`](samples/mmtel.conf.xml); a populated example
covering every database-backed section is
[`sql/cfg_sample.sql`](../sql/cfg_sample.sql). The sandbox test config is
[`tests/fs_sandbox/conf/freeswitch.xml`](../tests/fs_sandbox/conf/freeswitch.xml)
plus [`tests/fs_sandbox/cfg_ics_extra.sql`](../tests/fs_sandbox/cfg_ics_extra.sql).

---

## 6. Accepted limitations summary

These are deliberate, reviewed tradeoffs — not bugs. Each is documented in
depth (with the reasoning and the code location) in
[README.md "Operational notes / known limitations"](../README.md#operational-notes--known-limitations)
and in the per-sub-project sections of [HANDOFF.md](../HANDOFF.md). Summary:

| Area | Limitation |
|---|---|
| Charging | `on-ocs-failure=continue` is fail-open (no CCR-T for a session the OCS may have opened); `max-diversions` bounds CFB/CFNR only, not CFU |
| LI | Real X1/X2/X3 wire transport (ETSI/3GPP encodings, IPsec) is a `mode="external"` stub; X3 unavailable for I2-originated calls |
| SRVCC | Anchor/dialog state is node-local RAM — a hard node/DC failover drops in-flight anchored calls even though persistent state survives in Redis; STN-SR must land on the owning cluster node (305 redirect otherwise); dynamic STN-SR negotiation over I1 is out of scope |
| ECT | AS-side barring is checked-and-logged only, not enforced at the media plane (S-CSCF re-application relied upon in real IMS) |
| Identity/Resolve | `mode="external"` LNP/ENUM/RAVEL/STIR-cert/LI-transport backends are all stub seams that log and fall through to the local table |
| Emergency/MPS | No active-call preemption; "front of queue" is a header passthrough, not a real admission queue; trust boundary relies on the upstream E-CSCF/S-CSCF |
| STIR | `attest` level is config-driven, not derived from subscriber relationship; `verstat` is not yet injected into the terminating P-Asserted-Identity |
| Roaming | The AS marks/routes but cannot force VPLMN bearer break-out; `home-network-id` is reported only |
| Registration | REGISTER read-modify-write is not atomic across concurrent re-REGISTERs; P-Associated-URI/GRUU are unavailable from a real SIP REGISTER in this environment (API-only) |
| Media | An announcement blocks the session thread for its clip duration (accepted since announcements are opt-in per clip) |
| Testing | The sandbox drives an on-box SIP loopback; a genuine UAC `BYE` releasing a real (non-loopback) call end-to-end remains the one recommended follow-up integration test |
| Hooks | `PRE_ANSWER` is not a pre-200-OK gate — event handlers are notifications, not interceptors; validate-then-execute means all-or-nothing *validation*, not rollback of an action already applied; reference Go/Python handlers are a separate follow-on plan |

