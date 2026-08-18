# mod_mmtel — Architecture

**Audience:** engineers extending, operating, or integrating mod_mmtel; reviewers
assessing the design. Assumes familiarity with FreeSWITCH module concepts and
IMS/MMTel terminology.

**Scope:** mod_mmtel (MMTel + SCC Application Server) and its dependency on
mod_diameter. Configuration parameters are documented separately in
[CONFIGURATION.md](CONFIGURATION.md); this document covers *structure, flow, and
decisions*.

---

## 1. Context & goals

mod_mmtel is a stateful FreeSWITCH C module that implements a 3GPP **MMTel
Application Server** and **SCC-AS** (Service Centralization & Continuity). It is
invoked by an S-CSCF (Kamailio) over the **ISC** interface as an iFC-triggered
AS, applies the TS 24.6xx supplementary-service suite, normalises numbers,
orchestrates media/announcements, and anchors calls for SRVCC and mid-call
services.

**Design goals**

| Goal | How it is met |
|------|---------------|
| Control-plane only | Runs with `bypass_media=true`; media stays end-to-end on Kamailio/RTPEngine except when an announcement/conference/anchor is required. |
| Stateless FS nodes, shared state | All cross-call/cross-node state (registrations, dialog counts, anchors, charging quota, config last-good) lives in **Redis**; any node can serve any call. |
| Hot-reconfigurable | Config (database-sourced by default, `mmtel.conf` bootstrap-only) reloads atomically via build-then-swap with no call impact; a background thread keeps nodes converged on the latest database revision. |
| Diameter isolated | Sh/Ro/Rf talk to the network through **mod_diameter** via a channel-variable contract, not linked code. |
| Fail-safe defaults | Emergency/MPS bypass barring; config falls back to a Redis last-good copy at boot; HSS/OCS failure behaviour is a policy knob. |

---

## 2. System context

```
                    +-----------------------------+
                    |      Kamailio (S-CSCF)       |
                    |   iFC / ISC trigger to AS    |
                    +--------------+--------------+
                                   │ ISC (SIP, bypass_media)
                                   ▼
                    +-----------------------------+
                    |    FreeSWITCH  mod_sofia     |
                    +--------------+--------------+
                                   │ channel + events
       ┌───────────────────────────┼───────────────────────────────┐
       │                        mod_mmtel                            │
       │  app: mmtel_inbound        api: mmtel <subcmd>              │
       │  ┌───────────┐ ┌────────────┐ ┌───────────┐ ┌───────────┐  │
       │  │ Number    │ │ Supp-svc   │ │ Media /   │ │ Identity/ │  │
       │  │ analysis  │ │ engine     │ │ MRFP      │ │ STIR      │  │
       │  └───────────┘ └────────────┘ └───────────┘ └───────────┘  │
       │  ┌───────────┐ ┌────────────┐ ┌───────────┐ ┌───────────┐  │
       │  │ Registrar │ │ Anchor /   │ │ Charging  │ │ Emerg /   │  │
       │  │           │ │ SRVCC/ECT  │ │ (Ro)      │ │ MPS/Roam/LI│ │
       │  └───────────┘ └────────────┘ └───────────┘ └───────────┘  │
       └──────┬────────────────────────────────┬────────────────────┘
              │ channel vars + diameter_request │ hiredis
              ▼                                 ▼
     +-------------------+              +-----------------------+
     |   mod_diameter    |              |        Redis          |
     | (freeDiameter)    |              | state / cache / HA    |
     +---------+---------+              +-----------------------+
       │Sh(UDR)  │Ro(CCR)  │Rf(ACR)
       ▼         ▼         ▼
     +-----+  +-----+  +-----+
     | HSS |  | OCS |  | CDF |
     +-----+  +-----+  +-----+
```

**Trust / process boundaries**

- **mod_sofia ↔ mod_mmtel:** in-process. mmtel reads/writes channel variables and executes dialplan apps (`respond`, `bridge`, `conference`, …).
- **mod_mmtel ↔ mod_diameter:** in-process but decoupled — mmtel sets channel vars and calls the `diameter_request` app; mod_diameter maps AVPs and issues the wire request.
- **mod_mmtel ↔ Redis:** network (hiredis). Single-endpoint or Redis Cluster with cross-DC DR.
- **mod_mmtel ↔ external cert store (STIR):** filesystem (PEM) + Redis cert cache.

---

## 3. Module decomposition

One translation unit per concern under [`src/`](../src). Roles:

| File | Role |
|------|------|
| [`mod_mmtel.c`](../src/mod_mmtel.c) | Module entry: load/shutdown, registers the `mmtel_inbound` app and `mmtel` API, binds events, and runs the **call pipeline** (§4). |
| [`mm_config.c`](../src/mm_config.c) | Reads `mmtel.conf`'s bootstrap stub (XML: redis-*, `<ha>`, the two DSNs) and the configuration-database rows (via `mm_cfg_db.c`, flat-snapshot reader; `mm_cfg_blob.c`, the Redis last-good row-snapshot codec); **build-then-swap** reload; refcounted config generations; HA config parse. |
| [`mm_redis.c`](../src/mm_redis.c) | Redis client: connection pool, single-endpoint + **Cluster** (CRC16 slot routing, MOVED/ASK) and **DR failover**. |
| [`mm_analysis.c`](../src/mm_analysis.c) | Number analysis: location→DN-set resolution, numbering plans (normalise + categorise). |
| [`mm_profile.c`](../src/mm_profile.c) | Subscriber profile fetch (Sh/HSS via mod_diameter), Redis profile cache, wildcard-IMPU canonicalisation. |
| [`mm_services.c`](../src/mm_services.c) | Supplementary-service engine: barring/ACR verdict, OIR/OIP, CDIV routing, CW, AoC. |
| [`mm_supp.c`](../src/mm_supp.c) | CONF (ad-hoc conference) detection + routing to `mod_conference`. |
| [`mm_media.c`](../src/mm_media.c) | MRFP/media orchestration: announcements, PRBT/network ringback. |
| [`mm_anchor.c`](../src/mm_anchor.c) | B2BUA anchor bookkeeping (owner-pointer in Redis); two-slot per-IMPU anchor table (active + held); `CHANNEL_HOLD`/`UNHOLD` tracking; multi-session SRVCC access-leg swap (transfers the active **and** held call under one STN-SR) + post-handover retrieve. |
| [`mm_transfer.c`](../src/mm_transfer.c) | ECT: `REFER` handling on anchored legs. |
| [`mm_reg.c`](../src/mm_reg.c) | Registrar: multi-device registration state, active-dialog counters, MWI. |
| [`mm_charging.c`](../src/mm_charging.c) | Ro online charging: CCR trigger, quota tasks, hangup finalisation. |
| [`mm_resolve.c`](../src/mm_resolve.c) | ENUM / LNP resolution (category/prefix-triggered). |
| [`mm_emerg.c`](../src/mm_emerg.c) | Emergency-session + MPS classification. |
| [`mm_roam.c`](../src/mm_roam.c) | Roaming policy (home/LBO/TRF), anchor decision. |
| [`mm_stir.c`](../src/mm_stir.c) | STIR/SHAKEN sign (STI-AS) + verify (STI-VS) + spam action. |
| [`mm_li.c`](../src/mm_li.c) | Lawful intercept: warrant check, X2 (IRI) events, X3 (CC) media fork. |
| [`mm_imssf.c`](../src/mm_imssf.c) | IM-SSF CAMEL detection-point event emission. |
| [`mm_crc16.c`](../src/mm_crc16.c) | CRC16 for Redis Cluster key→slot hashing. |
| [`mm_hook.c`](../src/mm_hook.c) | External policy hook driver: curl-handle pool + HTTP POST, circuit breaker wiring, async worker pool for the event-bound points, and applying a validated plan's actions to the channel. |
| [`mm_hook_plan.c`](../src/mm_hook_plan.c) | Pure plan model + validation rules (terminal-action rule, header-name/CRLF checks, `mmtel_*` namespace guard, per-point action legality). FreeSWITCH-free and JSON-free, same reasoning as `mm_cfg_blob.c`, so it compiles and tests standalone. |
| [`mm_hook_json.c`](../src/mm_hook_json.c) | cJSON marshalling: builds the hook request body from a session + config, parses a handler's response into a plan (enforcing validate-then-execute). |
| [`mm_hook_breaker.c`](../src/mm_hook_breaker.c) | Consecutive-failure circuit breaker, one instance per hook point; time is a parameter rather than read internally so the cooldown is testable without sleeping. |

mod_diameter ([`../../mod_diameter/src`](../../mod_diameter/src)):
`mod_diameter.c` (app/API), `dm_config.c` (dictionary + app/command/AVP templates),
`dm_codec.c` (AVP ↔ channel-var encode/decode), `dm_transaction.c` (request/answer,
timeout, fire-and-forget).

---

## 4. The call pipeline

`mmtel_inbound` ([`mod_mmtel.c:36`](../src/mod_mmtel.c)) is the dialplan app the
S-CSCF routes each ISC leg to, with `direction=orig|term`. The pipeline (term
leg shown; orig differs where noted):

```
mmtel_inbound(direction=term)
  1. acquire config generation (refcounted); require <number-analysis>
  2. SRVCC short-circuit: if R-URI matches stn-sr user-part -> mm_anchor_srvcc() and return
  3. Derive served IMPU  (term: Request-URI | orig: P-Asserted-Identity), canonicalise
  4. Emergency/MPS classify (mm_emerg_classify)
  5. Lawful-intercept warrant check (mm_li_check); if hit -> set liid, emit setup IRI (X2)
  6. Hook ON_INVITE (mm_hook_run): served IMPU known, Sh dip has not happened yet ->
     user_data omitted; a REJECT/DROP here saves the HSS round trip entirely
  7. Profile fetch (mm_profile_get -> Sh/HSS + Redis cache); on-hss-failure policy applies
  8. Number analysis on caller + callee (mm_analysis_run); export mmtel_* channel vars
  9. term only: ENUM/LNP resolve (mm_resolve_run); re-analyse on RN if ported
 10. Roaming classify (mm_roam_classify) -> policy + anchor decision
 11. term + vs_enabled: STIR verify inbound Identity -> mmtel_verstat (non-blocking)
 12. term + spam_configured: reputation check -> announce / reroute / reject
 13. Hook PRE_ROUTING (mm_hook_run): the primary integration point -- profile,
     analysis, ENUM/LNP, roaming, STIR verstat are all known; barring/routing have not run
 14. Barring/ACR verdict (mm_services_check_barring); emergency/MPS bypass.
     reject -> announcement + respond 433/603 + hangup + IRI + IM-SSF(ss) ; return
 15. dry_run -> return here (probe mode, no side effects)
 16. Registration gating: busy snapshot, mm_reg_dialog_incr()
 17. Anchor decision: mm_anchor_needs | roam.needs_anchor | LI CC
        -> set mmtel_anchor=1, PRBT/RBT vars, mm_li_cc_attach() (X3 media fork)
 18. CONF: if R-URI is the conference factory -> mm_supp_conf_route(); return
 19. orig + as_enabled: STIR sign -> mmtel_identity (Identity header for egress)
 20. IM-SSF setup DP (mm_imssf_fire)
 21. Hook PRE_ANSWER (mm_hook_run): last synchronous moment before hand-off to
     routing -- not a pre-200-OK gate (FEATURES.md §3.24); once the far leg is
     bridged mod_mmtel cannot hold its own SIP response
 22. Route (mm_services_route): apply CDIV/OIR, pick target, bridge toward S-CSCF
```

Everything after step 14's verdict runs only for allowed, non-probe calls. Each
exit path releases the config generation reference. `ON_RESPONSE` and
`POST_DIAL` are not in this synchronous listing — they are event-bound
notifications fired from FreeSWITCH event handlers, not pipeline steps; see
§5.

---

## 5. State & event model

mod_mmtel is **event-driven beyond the initial leg**. The synchronous pipeline
sets up the call; asynchronous handlers finish supplementary services and
housekeeping. Bindings registered at load
([`mod_mmtel.c:743`](../src/mod_mmtel.c)):

| Event | Handler | Purpose |
|-------|---------|---------|
| `CHANNEL_ANSWER` | `mm_li_on_answer` | LI answer IRI (X2). |
| `CHANNEL_ANSWER` | `mm_imssf_on_answer` | IM-SSF answer DP. |
| `CHANNEL_HANGUP_COMPLETE` | `mm_charging_on_hangup` | Ro CCR-Terminate / final charging. |
| `CHANNEL_HANGUP_COMPLETE` | `mm_anchor_on_hangup` | Release the anchor owner-pointer. |
| `CHANNEL_HANGUP_COMPLETE` | `mm_reg_on_hangup` | Decrement the active-dialog counter. |
| `CHANNEL_HANGUP_COMPLETE` | `mm_li_on_hangup` | LI release IRI. |
| `CHANNEL_HANGUP_COMPLETE` | `mm_imssf_on_hangup` | IM-SSF disconnect DP. |
| `CHANNEL_PROGRESS` | `mm_hook_on_progress` | External policy hook `ON_RESPONSE`: enqueues onto the `mm_hook` worker pool, never blocks the event thread. |
| `CHANNEL_HANGUP_COMPLETE` | `mm_hook_on_hangup` | External policy hook `POST_DIAL`: fire-and-forget enqueue, same worker pool. |
| `CUSTOM sofia::transferor` | `mm_transfer_on_refer` | ECT: handle in-dialog `REFER`. |
| `CUSTOM sofia::register` / `unregister` / `expire` | `mm_reg_on_register` | Registrar state sync. |
| `CUSTOM sofia::mmtel::imssf` (reserved subclass) | — | IM-SSF emitted events. |

**Redis state keys** (all under `redis-key-prefix`, default `mmtel`):

| Data | Purpose | Lifetime |
|------|---------|----------|
| Subscriber profile cache | Avoid repeated Sh dips | `profile-cache-ttl` |
| Registration bindings / MWI | Multi-device reachability | REGISTER expiry |
| Active-dialog counter | CW / busy detection | `dialog-count-ttl` self-heal |
| Anchor owner-pointer | Which node owns an anchored call (`node-id`) | Call lifetime |
| Charging quota | Ro granted-units tracking | Call lifetime |
| STIR cert cache | Resolved verification certs | `cert-cache-ttl` |
| `<prefix>:config:rows` | Last-good config row snapshot for boot fallback (line-oriented codec, not XML) | Until next successful load |
| LI warrants | Active intercept targets | Operator-managed |

Because state is external, FreeSWITCH nodes are interchangeable — a call
answered on node A can be finalised by handlers on node B if fronted by a load
balancer, provided both share the Redis prefix.

---

## 6. Configuration lifecycle

Detail in [CONFIGURATION.md §1](CONFIGURATION.md#1-how-configuration-is-loaded).
Architecturally significant properties:

- **Refcounted generations.** `mm_config_acquire()` hands the pipeline a pinned `mm_cfg_gen_t`; a reload builds a *new* generation and atomically swaps the current pointer under a mutex. In-flight calls keep their generation until they release it, then it is freed. No lock is held across the call.
- **Build-then-swap.** A reload reads the current rows (database, or the bootstrap-only XML for `mmtel.conf` itself) and validates the *entire* config into a side generation; only a fully valid config is published. A bad edit (missing `scscf-gateway`, bad regex, an array cap exceeded, unopenable DN file) leaves the running config untouched and returns an error.
- **Redis last-good.** After each successful database load, the row snapshot is encoded by `mm_cfg_blob.c` and cached at `<prefix>:config:rows` — not serialized XML. If the configuration database is unreachable **at boot**, the last-good copy is decoded and loaded so the node still starts (`mmtel status` then reports `source=redis` instead of `source=db`).
- **Background sync.** A revision-polling thread (`mm_sync.c`, shared with number-analysis) watches `cfg_config.revision` and rebuilds when the database is ahead, sped up by a Redis pub/sub "check now" hint on `mmtel:invalidate` whose payload is never parsed for meaning. `mmtel reload` remains the unconditional rebuild; `mmtel cfg-sync`/`na-sync` force an immediate but still revision-gated cycle.
- **Redis bootstrap is separate.** The Redis client + `<ha>` block are parsed *before* the main config (the client is needed for the last-good fallback), and the five `redis-*` params accept `MMTEL_REDIS_*` env overrides.

---

## 7. mod_diameter integration (the channel-variable contract)

mod_mmtel never links Diameter code. It:

1. Sets input channel variables (e.g. `sip_to_uri`, `cc_request_type`, `caller_id_number`).
2. Executes `diameter_request app=<App> command=<Cmd> [fire-and-forget=true]`.
3. Reads results from `${diameter_result}`, `${diameter_result_code}`, and `${diameter_avp_<Path>}`.

mod_diameter's `diameter.conf` (see [CONFIGURATION.md §3](CONFIGURATION.md#3-diameterconf-reference-mod_diameter))
declares the AVP **templates**; `source="var"` pulls from a channel variable at
call time, `source="const"` inserts a literal. This keeps the AVP wire mapping
operator-editable without recompiling either module, and lets Rf be added as
config-only.

Interfaces used: **Sh** (UDR/PNR — profile), **Ro** (CCR — online charging),
**Rf** (ACR — offline charging, config-only).

---

## 8. HA / geo-redundancy (SP12)

When `<ha redis-cluster="true">` is set, `mm_redis.c` becomes a Redis Cluster
client:

- **Slot routing.** Each key is hashed (CRC16, [`mm_crc16.c`](../src/mm_crc16.c)) to one of 16384 slots; the op is sent to the owning master. `MOVED`/`ASK` redirects are followed (bounded redirect cap). Topology is learned from `CLUSTER SLOTS` starting from the configured seed nodes.
- **DR failover.** Every op's terminal outcome feeds a health counter. After `failover-threshold` consecutive hard primary failures, the active side switches to the `<dr>` seed set (node table + slot map rebuilt, `failover_count++`, `MM_HA failover redis-dc=dr` logged); the tripping op retries once against DR.
- **Fail-back.** A downed primary is re-probed every `failback-probe-secs`.
- **Byte-identical single-endpoint.** With `<ha>` absent or `redis-cluster="false"`, the code path is the original single-endpoint client — HA adds no overhead when off.

Observability: `mmtel ha probe` forces a probe; `mmtel status` reports
`active-dc`, `nodes-reachable`, `slot-coverage`, `failovers`.

---

## 9. Key decisions & trade-offs

| Decision | Rationale | Trade-off |
|----------|-----------|-----------|
| **Control-plane only (`bypass_media`)** | MMTel AS must not anchor media by default; keeps FS CPU low, media latency minimal. | Announcements/conference/anchor require an explicit media detour (re-INVITE), adding signalling complexity for those cases. |
| **Redis for all shared state** | Stateless, horizontally scalable FS nodes; survives node loss. | Redis is a hard dependency and a failure domain; mitigated by Cluster + DR and last-good config cache. |
| **Diameter via channel vars, not linked** | AVP mapping is operator-editable; modules deploy/upgrade independently; Rf is config-only. | Contract is stringly-typed (channel-var names) — a rename must be coordinated across `mmtel.conf` and `diameter.conf`. |
| **Build-then-swap refcounted config** | Zero-impact hot reload; a bad config can never partially apply. | Two generations briefly coexist in memory during cutover. |
| **One file per concern** | Small, reviewable units; TDD per sub-project. | More files; cross-cutting flows (the pipeline) span many of them. |
| **Emergency/MPS bypass barring by default** | Regulatory: priority calls must not be blocked by subscriber barring. | Operators must *opt in* to charge emergency (`charge="true"`). |
| **STIR verstat non-blocking** | A verification failure stamps `mmtel_verstat` but does not drop the call. | Terminating-UE verstat delivery into P-Asserted-Identity is deferred (privacy coordination with OIR/TIR). |
| **External policy via HTTP/JSON hook** | Vendor schema knowledge (Huawei ATS9900 Sh extensions) leaves C entirely — mod_mmtel forwards raw XML + call context and executes the structured plan an external handler returns; see [`HSS_UDA_MMTEL_XML.md`](HSS_UDA_MMTEL_XML.md) §7. | A new network dependency in the call path at three synchronous pipeline points, bounded by `timeout_ms`, a per-point circuit breaker, and a configurable fail-policy (`FAIL_OPEN` default). |

---

## 10. Interfaces at a glance

**Dialplan apps**

| App | Module | Purpose |
|-----|--------|---------|
| `mmtel_inbound direction=orig\|term` | mod_mmtel | Run the MMTel pipeline on an ISC leg. |
| `diameter_request app=<A> command=<C> [fire-and-forget=true]` | mod_diameter | Issue a Diameter request. |

**ESL / fs_cli APIs** (`mmtel <subcmd>` — [`mod_mmtel.c:330`](../src/mod_mmtel.c)):
`status`, `anchors`, `reload`, `flush_cache [impu]`, `analyze <number> …`,
`mwi <impu> …`, `register`/`unregister`/`reg <impu>`, `emerg`, `stir sign|verify`,
`roam`, `li`, `imssf test`, `hook test <point>`, `ha probe`. mod_diameter
exposes `diameter` (status / request) similarly.

**Channel-variable contract (selected).** Inputs read by the pipeline:
`caller_id_number`, `sip_req_uri`/`destination_number`, `sip_P-Asserted-Identity`,
`sip_h_P-Access-Network-Info`, `sip_Identity`, plus overrides
`mmtel_pai`/`mmtel_req_uri`/`mmtel_pani`, `mmtel_dry_run`,
`mmtel_on_hss_failure`/`mmtel_on_ocs_failure`. Outputs set for the dialplan:
`mmtel_caller_e164`, `mmtel_callee_e164`, `mmtel_call_category`, `mmtel_lrn`,
`mmtel_npdi`, `mmtel_user_location`, `mmtel_dn_set`, `mmtel_enum_target`,
`mmtel_anchor`, `mmtel_prbt`/`mmtel_rbt`, `mmtel_identity`, `mmtel_verstat`,
`mmtel_served_impu`, `mmtel_direction`, `mmtel_callee_busy`.

---

## 12. Number-analysis snapshot lifecycle

The number-analysis subsystem uses a **refcounted snapshot model** that mirrors
the config-generation lifecycle (§6) but at a finer grain: individual DN-set
indexes can be rebuilt and replaced without rebuilding the whole set.

### 12.1 Snapshot build and publish

A snapshot (`mm_na_index_t`) owns a memory pool containing every dn-set index,
plan table, trie, range array, and regex list built from one database query.
Building a snapshot is off the call path: the sync thread (`mm_sync.c`, shared
with the configuration-database sync phase, [§6](#6-configuration-lifecycle)) does
it, then calls `na_publish()` in `mm_analysis.c`.

`na_publish()` atomically swaps the current pointer under `an->mutex`:

```
old snapshot ◄── an->cur
                      │
     new snapshot ────┘  (mm_na_index_ref already held by builder)
     an->cur = new
     mm_na_index_unref(old)
         └── if refcount hits 0: mm_na_index_destroy(old) immediately
             otherwise:          last reader destroys it on na_release()
```

The lock is held only for the pointer swap; no lock is held across the
DB query, the index build, or any call processing.

### 12.2 Copy-on-write (CoW) scoped rebuilds

When `na_change_log` reports a change scoped to specific DN-sets (scope
`dnset`), the sync thread calls `mm_na_index_build_cow()` rather than a full
rebuild. The new snapshot:

- **Rebuilds** each dirty DN-set from fresh DB rows.
- **Adopts** every clean DN-set by incrementing its reference count and sharing
  the pointer (`mm_na_index_ref` on the set). The clean sets' pools are not
  copied.

A DN-set index (`mm_na_dnset_idx_t`) is therefore the copy-on-write unit: it
has its own refcount, separate from the snapshot. A set adopted by N snapshots
has a refcount of N; it is freed when the last snapshot that holds it is retired.

Plans are **not** shared across snapshots. A DN-set stores only the plan id;
it resolves against the current snapshot's plan table on each lookup. This
avoids a use-after-free when two snapshots retire out of order.

### 12.3 Live-update thread and debounce

The sync thread wakes on two signals:

1. **Periodic poll** — every `poll-interval` seconds it reads `na_config.revision`
   and compares it with the last built revision.
2. **Redis pub/sub hint** — when a message arrives on `channel`, the thread
   is kicked immediately (`mm_sync_kick()`).

Both signals flow through a **debounce timer**: a signal arms a deadline
`now + debounce-ms`; subsequent signals within the window extend it. The rebuild
fires exactly once after the window expires. This collapses a provisioning burst
(e.g. 50 row updates followed by 50 publishes) into a single rebuild.

```
  signal 1 ──►  arm deadline T+debounce_ms
  signal 2 ──►  extend to T'+debounce_ms
  ...
  deadline expires ──► rebuild (one call to mm_analysis_rebuild / mm_analysis_rebuild_cow)
```

If `na_change_log` contains no rows covering the revision gap, or if the log
has been pruned, the thread falls back to a full rebuild rather than skipping
the change or stalling.

### 12.4 Reader path

Every call to `mm_analysis_run()` or `mm_analysis_explain()` acquires the
current snapshot via `na_acquire()` (lock → increment refcount → unlock) and
releases it via `na_release()` (lock → decrement refcount → unlock; destroy if
zero). The lock is never held across the analysis computation. A snapshot that
is retired while a call is mid-flight stays alive until `na_release()` drops the
last reference.

### 12.5 Diagnostic commands

| Command | Output |
|---------|--------|
| `mmtel status` | `number-analysis revision: N`, `sync: thread=running subscriber=up\|down`, `rebuilds=N cycles=N`. |
| `mmtel na-sync` | Forces an immediate revision check and rebuild if stale. |
| `mmtel analyze <number> [called\|calling] [call-source=<cs>] [candidates]` | Resolves the number and optionally lists every candidate structure with winner marked. |
| `sqlite3 <db> < sql/na_lint.sql` | Flags priority inversions (short high-priority prefix masking a specific DN) before they cause a misroute. |

Configuration parameters for the live-update system are documented in
[CONFIGURATION.md §2.3](CONFIGURATION.md#23-number-analysis--digit-analysis--routing).

---

## 11. Related documents

- [CONFIGURATION.md](CONFIGURATION.md) — every `mmtel.conf` / `diameter.conf` parameter.
- [INSTALLATION.md](INSTALLATION.md) — build, install, and commissioning.
- [`../mmtel.md`](../mmtel.md) — original technical spec + supplementary-service matrix (TS 24.6xx mapping).
- [`../HANDOFF.md`](../HANDOFF.md) — sub-project (SP1–SP12) implementation history.
- mod_diameter: [`../../mod_diameter/docs/mod_diameter_guide.md`](../../mod_diameter/docs/mod_diameter_guide.md).
