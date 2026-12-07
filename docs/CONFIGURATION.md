# mod_mmtel — Configuration Reference

This document describes every configuration parameter for the **mod_mmtel**
MMTel Application Server module, and the **mod_diameter** parameters that
mod_mmtel depends on (Sh subscriber lookup and Ro online charging).

Audience: operators deploying mod_mmtel on FreeSWITCH. It assumes you already
have a working FreeSWITCH + freeDiameter environment.

- Fully-commented sample: [`samples/mmtel.conf.xml`](samples/mmtel.conf.xml)
- Fully-commented sample: [`samples/diameter.conf.xml`](samples/diameter.conf.xml)

---

## 1. How configuration is loaded

mod_mmtel is configured from **two sources**:

- **`mmtel.conf`** (FreeSWITCH `autoload_configs`, a `<configuration
  name="mmtel.conf">` block) — a **bootstrap stub** carrying only what has to
  exist before a database connection is possible: Redis connectivity
  (`<settings>` redis-* params), the optional `<ha>` block, and **two DSNs** —
  `<config><db dsn=.../>` (module configuration) and `<number-analysis><db
  dsn=.../>` (digit analysis, unchanged from before this document's Task 12).
- **The configuration database** (schema: [`sql/cfg_schema.sql`](../sql/cfg_schema.sql),
  sample data: [`sql/cfg_sample.sql`](../sql/cfg_sample.sql)) — every other
  parameter: `<settings>` core params, `<media>`, `<conference>`,
  `<registration>`, `<identity>`, `<emergency>`, `<priority>`, `<roaming>`,
  `<lawful-intercept>`, `<stir>`, `<im-ssf>`.

mod_diameter reads **`diameter.conf`** the same (XML-only) way it always has —
§3 below is unaffected by this split.

`<config>` attributes (all on the `<db>` child, same shape as
`<number-analysis><db>` in §2.3):

| Attribute | Type | Default | Purpose |
|-----------|------|---------|---------|
| `dsn` | string | *(required)* | `switch_cache_db` DSN for the configuration database: `sqlite:///absolute/path` or `odbc://dsn:user:pass`. |
| `poll-interval` | int (s) | `30` | How often the sync thread polls `cfg_config.revision` for changes. |
| `debounce-ms` | int (ms) | `1000` | Collapse a burst of invalidation signals into one rebuild. |
| `channel` | string | `mmtel:invalidate` | Redis pub/sub channel the sync thread subscribes to; a publish here cuts rebuild latency from `poll-interval` seconds to `debounce-ms` milliseconds. |

```xml
<config>
  <db dsn="sqlite:///var/lib/freeswitch/db/mmtel_cfg.db"
      poll-interval="30" debounce-ms="1000" channel="mmtel:invalidate"/>
</config>
```

See [`samples/mmtel.conf.xml`](samples/mmtel.conf.xml) for the full bootstrap
stub (redis-*, optional `<ha>`, `<config>`, `<number-analysis>`).

Key behaviours implemented in [`mm_config.c`](../src/mm_config.c):

| Behaviour | Detail |
|-----------|--------|
| **Build-then-swap reload** | Unchanged. A bad generation leaves the running config untouched. |
| **Redis last-good cache** | After a successful DB load the row-set is cached at `<prefix>:config:rows`. Used at startup when the config database is unreachable. |
| **Required parameter** | `scscf-gateway` is mandatory. |
| **Live update** | `cfg_config.revision` is polled every `poll-interval`; a publish to `channel` cuts the latency. `mmtel reload` still forces an unconditional rebuild. |
| **Restart required** | The `redis-*` params, the `<ha>` block, and four hook scalars (`breaker_threshold`, `breaker_cooldown_secs`, `pool-size`, `worker-threads` — see §2.15). Everything else is hot. |

If the configuration database cannot be opened at all (bad DSN, permissions),
the error is `cannot open config dsn '<dsn>'`; if `<config>` itself is missing
from `mmtel.conf`, it is `<config> needs a <db dsn="..."/> element` — either
way the module refuses to start unless a `<prefix>:config:rows` Redis cache
from a prior successful load exists.

### Redis connection is bootstrapped separately

The Redis client is initialised **before** the main config load (see
[`mod_mmtel.c`](../src/mod_mmtel.c)), reading only the Redis params and the
`<ha>` block — both still plain `<settings>` params in `mmtel.conf`, since
the database itself is one of the things Redis coordinates access to.

| Param | Type | Default | Purpose |
|-------|------|---------|---------|
| `redis-host` | string | `127.0.0.1` | Redis host (state, profile cache, config cache). |
| `redis-port` | int | `6379` | Redis port. |
| `redis-timeout-ms` | int | `100` | Per-operation Redis timeout in ms. |
| `redis-pool-size` | int | `8` | Redis connection-pool size. |
| `redis-key-prefix` | string | `mmtel` | Prefix for all Redis keys this node writes. Use distinct prefixes to share one Redis across environments. |

These five Redis params can also be overridden by environment
variables (env wins over `mmtel.conf` at bootstrap):

| Env var | Overrides param |
|---------|-----------------|
| `MMTEL_REDIS_HOST` | `redis-host` |
| `MMTEL_REDIS_PORT` | `redis-port` |
| `MMTEL_REDIS_TIMEOUT_MS` | `redis-timeout-ms` |
| `MMTEL_REDIS_POOL_SIZE` | `redis-pool-size` |
| `MMTEL_REDIS_KEY_PREFIX` | `redis-key-prefix` |

### What is *not* in this file

Per-subscriber supplementary-service state (CDIV/CB/OIP/OIR/CW/etc.) is **not**
module configuration — it lives in subscriber profiles fetched over Sh/HSS and
cached in Redis. This document covers only the module-level `mmtel.conf` /
`diameter.conf` parameters.

---

## 2. `mmtel.conf` / configuration-database reference

`<ha>` (2.2) and `<number-analysis>` (2.3) are unchanged — they were already
database-driven (`<number-analysis>`) or stay as bootstrap XML (`<ha>`) before
this document's Task 12. Everything from 2.4 onward, plus the core params in
2.1, now lives in the configuration database instead of `mmtel.conf`.

**Shape.** [`sql/cfg_schema.sql`](../sql/cfg_schema.sql) mirrors the old XML
tree with two table shapes: `cfg_param` holds every scalar (what used to be a
`<param name= value=/>` or an element attribute), and a dedicated table per
repeating child element (`cfg_emergency_number`, `cfg_wildcard`, etc. — see
§2.14 for the full table-to-XML-element map). [`sql/cfg_sample.sql`](../sql/cfg_sample.sql)
is a populated example covering every section below; every SQL snippet in
this document is a fragment of it and is verified to load standalone.

**Section presence.** For `emergency`, `priority`, `roaming`,
`lawful-intercept`, `stir`, `im-ssf`, `ics` and `hook`, the section is
"present" — the equivalent of the XML element existing — only if
`cfg_section.enabled = 1`. `enabled = 0` **or a missing row** make the section
inert (for `stir`, only `mode` and `cert-cache-ttl` are read). The sections
`settings`, `media`, `conference`, `registration` and `identity` do **not**
consult the switch: their `cfg_param` rows are always read. Set the switch to
`1` for every section you use regardless. See
[DB_CONFIGURATION.md §3.2](DB_CONFIGURATION.md#32-section-switches--cfg_section).

**Dotted-name flattening.** A parameter that used to be a nested XML
attribute (rather than a top-level `<param>`) is flattened into `cfg_param`
with a dotted name, the nesting becoming the prefix:

| Section | Nested XML | Flattened `cfg_param` name |
|---------|-----------|------------------------------|
| `stir` | `<as enabled=.../>` | `as.enabled`, `as.attest`, `as.signing-key`, `as.x5u` |
| `stir` | `<vs enabled=.../>` | `vs.enabled`, `vs.iat-freshness`, `vs.trust-store` |
| `stir` | `<spam threshold=.../>` | `spam.threshold`, `spam.action`, `spam.target`, `spam.announce-id` |
| `identity` | `<resolve mode=.../>` | `resolve.mode`, `resolve.external-gateway` |
| `identity` | `<resolve><lnp enabled=.../>` | `lnp.enabled`, `lnp.trigger-categories`, `lnp.trigger-prefix` |
| `identity` | `<resolve><enum enabled=.../>` | `enum.enabled`, `enum.trigger-categories`, `enum.trigger-prefix` |
| `media` | `<ringback tone=.../>` | `ringback.tone` |

**Array caps are hard errors.** The XML loader used to truncate a repeating
element silently past its array bound. The database loader (`mm_cfg_list_cap()`
in [`mm_cfg_db.c`](../src/mm_cfg_db.c)) instead **fails the whole generation**
— reload is rejected, the previous generation keeps serving — when a list
table has more rows than the fixed C array it fills. The caps (verified
against [`mm_config.h`](../src/mm_config.h) / [`mm_redis.h`](../src/mm_redis.h)):

| Table | Cap | Constant |
|-------|-----|----------|
| `cfg_emergency_number` | 16 | `MM_EMERG_NUM_MAX` |
| `cfg_priority_namespace` | 8 | `MM_MPS_NS_MAX` |
| `cfg_roaming_visited` | 32 | `MM_ROAM_MAX` |
| `cfg_li_endpoint` | 8 | `MM_LI_EP_MAX` |
| `cfg_announcement` | 8 | (fixed array size, no named constant) |
| `cfg_wildcard` | 32 | `MM_WILDCARD_MAX` |
| `cfg_lnp_map` | 64 | `MM_RESOLVE_MAP_MAX` |
| `cfg_enum_map` | 64 | `MM_RESOLVE_MAP_MAX` |
| `cfg_stir_cert` | 8 | `MM_STIR_CERT_MAX` |
| `cfg_imssf_trigger` | 4 | bounded by its `dp` primary key, not a cap check |
| `<ha><primary>` / `<dr>` node lists (still XML) | 16 each | `MM_REDIS_SEED_MAX` |

`cfg_imssf_trigger` is the one exception worth calling out: an unrecognised
`dp` value is **not** rejected by the loader (unlike `tools/cfg_convert.py`,
which aborts the migration on one) — it is silently ignored, since only the
four known detection points arm anything.

### 2.1 `settings` — core parameters

Each row is `('settings', '<name>', '<value>')` in `cfg_param`. The five
`redis-*` params stay in `mmtel.conf`'s `<settings>` XML block (§1) — they are
not part of the `settings` database section.

| Param | Type | Default | Purpose |
|-------|------|---------|---------|
| `scscf-gateway` | string | *(none — required)* | **Required.** Sofia gateway name used to route the leg back to the S-CSCF after MMTel processing. |
| `cs-gateway` | string | `""` | Sofia gateway for CS origination (T-ADS, [FEATURES.md §3.22](FEATURES.md#322-ics-t-ads--i2gm-cs-origination)). Unset disables T-ADS. |
| `ccbs-recall-window` | int (s) | `3600` | How long a CCBS registration stays valid for the recall. |
| `profile-cache-ttl` | int (s) | `300` | TTL for a subscriber profile cached in Redis after an Sh fetch. |
| `max-diversions` | int | `5` | Max chained call-diversion (CDIV) hops before the loop is broken (loop-prevention per TS 24.604). |
| `no-reply-timer` | int (s) | `20` | No-reply timeout for CFNR / no-answer forwarding. |
| `on-hss-failure` | `continue` \| `reject` | `continue` | What to do when the subscriber profile cannot be fetched. `continue` = proceed with an empty profile; `reject` = fail the session. Overridable per-call via channel var `mmtel_on_hss_failure`. |
| `on-ocs-failure` | `terminate` \| `continue` | `terminate` | What to do when Ro online charging (OCS) is unreachable/denied. `terminate` = drop the call; `continue` = allow it through. Overridable per-call via `mmtel_on_ocs_failure`. |
| `default-domain` | string | `ims.test` | Home domain appended when a bare user needs a full SIP URI. |
| `stn-sr` | string | `""` | SRVCC: the Request-URI the MSC targets for Session Transfer (STN-SR). Empty disables SRVCC anchoring. |
| `reverse-stn` | string | `""` | Reverse SRVCC: the Request-URI that triggers a CS->PS handover back to VoLTE. Empty disables reverse-SRVCC anchoring. |
| `e-stn-sr` | string | `""` | Emergency SRVCC (EATF): the Request-URI that triggers a PS->CS handover for an emergency call. Only honoured when `eatf=true`; otherwise inert. |
| `eatf` | bool | `false` | Deploys this node as an EATF (Emergency Access Transfer Function). Gates `e-stn-sr` — set `true` on nodes that serve emergency-SRVCC handovers. |
| `node-id` | string | `fs-node-1` | This node's identity, stored in the Redis anchor owner-pointer (SCC-AS B2BUA / HA). Must be **unique per node**. |
| `anchor-media-mode` | `full` \| `proxy` | `full` | Media-anchor mode for the SCC-AS B2BUA. `full` = anchor media (supported); `proxy` is rejected/hibernated in this build — leave `full`. |

**Examples**

Minimal viable settings:
```sql
INSERT INTO cfg_config (id, revision) VALUES (1, 1);
INSERT INTO cfg_section (section, enabled) VALUES ('settings', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('settings', 'scscf-gateway', 'scscf');
```

Production, distinguishing HSS/OCS failure policy from the defaults:
```sql
INSERT INTO cfg_section (section, enabled) VALUES ('settings', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('settings', 'scscf-gateway',  'scscf-pop1'),
  ('settings', 'node-id',        'fs-pop1-node-3'),
  ('settings', 'on-hss-failure', 'reject'),      -- strict: no profile, no call
  ('settings', 'on-ocs-failure', 'terminate'),
  ('settings', 'default-domain', 'ims.operator.net');
```
(`redis-host` / `redis-key-prefix` that differ per POP still live in each
node's own `mmtel.conf`, not in the shared configuration database — see §1.
`node-id`, `scscf-gateway` and the rest of `section='settings'` are shared by
every node pointed at the same configuration database; point distinct nodes
at distinct DSNs if they need different values.)

#### 2.1.1 SRVCC variants — `stn-sr` / `reverse-stn` / `e-stn-sr` / `eatf`

All four are `cfg_param` rows under `section='settings'`, alongside the other
core params (2.1).

- `stn-sr` — PS->CS forward SRVCC trigger R-URI. Empty disables forward SRVCC anchoring.
- `reverse-stn` — CS->PS reverse SRVCC trigger R-URI. Empty disables reverse-SRVCC anchoring.
- `e-stn-sr` — PS->CS emergency SRVCC (EATF) trigger R-URI; **inert unless `eatf=true`**.
- `eatf` — deploys this node as an EATF, gating `e-stn-sr`; default `false`.

### 2.2 `<ha>` — Redis HA / geo-redundancy (SP12)

Optional. Enables primary/DR Redis failover. Parsed by
`mm_config_parse_ha()`. Attributes on `<ha>`, seed nodes under `<primary>`
and `<dr>`.

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `redis-cluster` | `true`\|`false` | `false` | Treat seed nodes as a Redis Cluster. If `true` but no `<primary>` node is given, it silently falls back to single-endpoint (warning logged). |
| `failover-threshold` | int | `3` | Consecutive primary failures before switching to DR. |
| `failback-probe-secs` | int (s) | `10` | Re-probe cadence for a downed primary before failing back. |
| `<primary><node host= port=/>` | list | — | Primary seed nodes (max 16). `port` defaults to `6379`. |
| `<dr><node host= port=/>` | list | — | Disaster-recovery seed nodes (max 16). |

**Example** — 3-node primary cluster with a DR cluster in another site:
```xml
<ha redis-cluster="true" failover-threshold="3" failback-probe-secs="10">
  <primary>
    <node host="10.1.0.10" port="7000"/>
    <node host="10.1.0.11" port="7001"/>
    <node host="10.1.0.12" port="7002"/>
  </primary>
  <dr>
    <node host="10.2.0.10" port="7000"/>
    <node host="10.2.0.11" port="7001"/>
    <node host="10.2.0.12" port="7002"/>
  </dr>
</ha>
```
Single-endpoint (no HA): omit the whole `<ha>` block — the `redis-host`/
`redis-port` settings are used directly.

### 2.3 `<number-analysis>` — digit analysis & routing

The digit-analysis engine ([`mm_analysis.c`](../src/mm_analysis.c)) resolves a
caller's location to a **DN-set**, matches the dialled number against that set,
and applies a numbering **plan** (normalisation + category tagging).
Configuration is DB-driven; the `<number-analysis>` element takes a single
child `<db>` with the following attributes:

| `<db>` attribute | Type | Default | Purpose |
|------------------|------|---------|---------|
| `dsn` | string | *(required)* | `switch_cache_db` DSN: `sqlite:///absolute/path` or `odbc://dsn:user:pass`. |
| `poll-interval` | int (s) | `30` | How often the sync thread polls `na_config.revision` for changes. Set to `0` to disable polling (subscriber-only mode); the subscriber still wakes the thread when a message arrives. |
| `debounce-ms` | int (ms) | `1000` | Collapse a burst of invalidation signals into one rebuild. The first signal (poll or pub/sub) arms a timer; later signals inside the window do **not** extend it (leading-edge window, so a steady stream cannot starve the rebuild). The rebuild fires when the window expires. |
| `channel` | string | `mmtel:na:invalidate` | Parsed for backward compatibility but **vestigial**: the sync thread only subscribes to the merged `<config>` channel (see §1, default `mmtel:invalidate`). Publishing here no longer speeds anything up — see the note below. |

> The sync thread's Redis subscription was consolidated onto the single
> `<config><db channel="...">` channel; `<number-analysis><db channel="...">`
> is still parsed and stored but nothing subscribes to it anymore. This is
> correctness-safe — the `poll-interval` sweep always catches the change,
> just up to `poll-interval` seconds later — but provisioning tooling that
> wants the fast pub/sub path for number-analysis changes should publish to
> the `<config>` channel (default `mmtel:invalidate`), not to
> `mmtel:na:invalidate`.

Minimal configuration (polling only, no pub/sub):

```xml
<number-analysis>
  <db dsn="sqlite:///var/lib/mmtel/na.db"/>
</number-analysis>
```

Full configuration with tuned live-update parameters:

```xml
<number-analysis>
  <db dsn="sqlite:///var/lib/mmtel/na.db"
      poll-interval="30"
      debounce-ms="500"
      channel="mmtel:na:invalidate"/>
</number-analysis>
```

The DSN uses FreeSWITCH `switch_cache_db` syntax: `sqlite:///absolute/path` for
SQLite, `odbc://dsn:user:pass` for an ODBC source.

**Live-update flow.** After committing a change to the database, increment
`na_config.revision` and optionally publish a hint (payload is ignored) to
the `<config>` channel (default `mmtel:invalidate`) — *not* the
`<number-analysis>` `channel` attribute; see the note above:

```sh
redis-cli publish mmtel:invalidate <new-revision>
```

The node applies the change within `debounce-ms` of the publish (or within
`poll-interval` seconds if no subscriber is present). See
[ARCHITECTURE.md §12](ARCHITECTURE.md#12-number-analysis-snapshot-lifecycle)
for the snapshot build-and-retire model.

#### 2.3.1 Schema

The database schema lives in [`sql/na_schema.sql`](../sql/na_schema.sql). The
key tables are:

| Table | Purpose |
|-------|---------|
| `na_config` | Global config row: `default_dn_set_id`, `global_plan_id`, `revision`. |
| `na_plan` | Named numbering plan; `fallback_plan_id` chains plans when no rule matches (depth ≤ 4, cycles rejected at build time). |
| `na_plan_rule` | One rule per row: `direction` (0=both, 1=calling, 2=called), `match_mode` (1=literal, 2=plain regex, 3=substitute), `match_expr`, `replace_tpl`, `category`, `priority`, `seq`. Rules are evaluated `priority DESC, seq ASC`; first match wins. |
| `na_dn_set` | Named DN-set linked to a plan. |
| `na_dn_entry` | DN membership entry: `match_type` 1=exact, 2=prefix, 3=range, 4=regex. |
| `na_dn_entry_attr` | Per-entry key/value metadata, surfaced as `mmtel_meta_<key>` channel variables on a match. |
| `na_pani_rule` | Extracts a location token from `P-Access-Network-Info`. |
| `na_location_rule` | Maps (call-source, token) to a location string; `token_re IS NULL` = wildcard, ranked by `priority DESC`. |
| `na_location_map` | Maps a location string to a DN-set. |
| `na_change_log` | Audit/delta log for Part 2 live-update (not read by Part 1). |

#### 2.3.2 Migration from XML

Use `tools/na_convert.py` to convert a legacy `<number-analysis>` XML block:

```sh
python3 tools/na_convert.py docs/samples/mmtel-number-analysis-legacy.xml > na.sql
sqlite3 /var/lib/mmtel/na.db < sql/na_schema.sql
sqlite3 /var/lib/mmtel/na.db < na.sql
```

The converter aborts if a `<dn file="...">` path is unreadable, preventing a
silently incomplete migration. See [`docs/samples/mmtel-number-analysis-legacy.xml`](samples/mmtel-number-analysis-legacy.xml)
for an example of the legacy XML format.

#### 2.3.3 Numbering plan rules

Rules in `na_plan_rule` are evaluated in `priority DESC, seq ASC` order,
filtered by `direction`. The first match wins. If no rule matches in the
selected plan, the engine follows `na_plan.fallback_plan_id` (up to 4 hops).

| `direction` value | Applies to |
|-------------------|------------|
| 0 | Both calling and called |
| 1 | Calling party only |
| 2 | Called party only |

| `match_mode` value | Meaning |
|--------------------|---------|
| 1 | Literal equality — no regex is compiled |
| 2 | Plain PCRE match (no substitution) |
| 3 | PCRE match with backreference substitution (`replace_tpl`, e.g. `+$1`) |

#### 2.3.4 DN-set membership

`mm_na_dnset_lookup()` resolves membership in four tiers, best match by
`(priority DESC, match_len DESC, id ASC)`:

1. **Exact hash** (`match_type=1`) — O(1).
2. **Prefix trie** (`match_type=2`) — longest-prefix-first, O(digits).
3. **Range segments** (`match_type=3`) — sorted array, binary search, O(log n).
4. **Regex list** (`match_type=4`) — evaluated in priority order.

#### 2.3.5 Reload

After updating the database the live-update sync thread (§2.3 `poll-interval` /
`channel`) applies changes automatically. For an immediate manual sync, run
`mmtel na-sync` or `mmtel reload` (or `reload mod_mmtel` from `fs_cli`).
A failed build (bad regex, missing tables, cycle in fallback chain) leaves the
current in-memory index untouched and returns an error string.

### 2.4 `emergency` — emergency sessions (SP7)

`cfg_param` rows under `section='emergency'`, plus the `cfg_emergency_number` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `service-urn-prefix` | string | `urn:service:sos` | URN prefix recognised as an emergency request. |
| `upstream-marker-var` | string | `""` | Channel variable set upstream to force emergency treatment (e.g. `sip_h_P-Emergency`). Empty = disabled. |
| `charge` | `true`\|`false` | `false` | Whether to run Ro charging for emergency sessions. Default is **un-charged**. |
| `cfg_emergency_number (seq, number)` | list | — | Dialled emergency numbers (max 16 — hard error past that), e.g. `112`, `911`, `999`. |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('emergency', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('emergency', 'service-urn-prefix',  'urn:service:sos'),
  ('emergency', 'upstream-marker-var', 'sip_h_P-Emergency'),
  ('emergency', 'charge',              'false');
INSERT INTO cfg_emergency_number (seq, number) VALUES (1, '112'), (2, '911'), (3, '999');
```

### 2.5 `priority` — MPS / priority service (SP7)

`cfg_param` rows under `section='priority'`, plus the `cfg_priority_namespace` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `bypass-barring` | `true`\|`false` | `true` | Whether MPS (Multimedia Priority Service) calls bypass call-barring. |
| `bypass-charging-deny` | `true`\|`false` | `false` | Whether an MPS call is exempted from a charging-driven hangup when the OCS is unreachable or a CCR fails (3GPP Rel-18 TS 24.173 CR 0150). Never bypasses an explicit `4012` (real credit-limit-reached) from a reachable OCS. |
| `cfg_priority_namespace (seq, name)` | list | — | Whitelist of accepted `Resource-Priority` namespaces (max 8 — hard error past that), e.g. `wps`, `ets`, `q735`. |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('priority', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('priority', 'bypass-barring',       'true'),
  ('priority', 'bypass-charging-deny', 'true');
INSERT INTO cfg_priority_namespace (seq, name) VALUES (1, 'wps'), (2, 'ets');
```

### 2.6 `roaming` — roaming / LBO / TRF (SP9)

`cfg_param` rows under `section='roaming'`, plus the `cfg_roaming_visited` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `mode` | `local`\|`external` | `local` | `external` is a seam stub in this build; use `local`. |
| `home-network-id` | string | `""` | Home PLMN identifier (reported in SP9 flows). |
| `default-policy` | `home`\|`lbo`\|`trf` | `home` | Policy when no `cfg_roaming_visited` row matches. |
| `cfg_roaming_visited (seq, match_expr, policy, route, anchor)` | list | — | Per-visited-network rule (max 32 — hard error past that). `match_expr` (required) matches the visited network; `policy` = `home`/`lbo`/`trf`; `route` = sofia route for break-out; `anchor=1` keeps media anchored (TRF). Rows are read `ORDER BY seq`; first match wins, so `seq` **is** the routing policy. |

- **LBO** (Local Break-Out): route media/signalling locally in the visited network.
- **TRF** (Transit & Roaming Function): anchor the call back for supplementary services.

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('roaming', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('roaming', 'mode',            'local'),
  ('roaming', 'home-network-id', 'ims.homeplmn.example'),
  ('roaming', 'default-policy',  'home');
INSERT INTO cfg_roaming_visited (seq, match_expr, policy, route, anchor) VALUES
  (1, 'visitedplmn-a.example', 'lbo', 'sofia/gateway/vplmn-a-brk/', 0),
  (2, 'visitedplmn-b.example', 'trf', 'sofia/gateway/vplmn-b-trf/', 1);
```

### 2.7 `lawful-intercept` — LI X1/X2/X3 (SP10)

`cfg_param` rows under `section='lawful-intercept'`, plus the `cfg_li_endpoint` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `mode` | `local`\|`external` | `local` | `local` writes IRI/CC to sink dirs (proof/testing); `external` targets a real LIG (stub in this build). |
| `iri-sink` | dir | `""` | X2 (IRI) sink directory (local mode). |
| `cc-sink` | dir | `""` | X3 (content-of-communication) sink directory (local mode). |
| `cfg_li_endpoint (seq, name, x2, x3)` | list | — | Named delivery endpoint topology (max 8 — hard error past that); config-only descriptor of X2/X3 targets. |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('lawful-intercept', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('lawful-intercept', 'mode',     'local'),
  ('lawful-intercept', 'iri-sink', '/var/lib/mmtel/li/iri'),
  ('lawful-intercept', 'cc-sink',  '/var/lib/mmtel/li/cc');
INSERT INTO cfg_li_endpoint (seq, name, x2, x3) VALUES
  (1, 'lig-1', 'sip:x2@lig.secure.example', 'sip:x3@lig.secure.example');
```
> Set `cfg_section.enabled = 0` (or omit the row) to leave LI inert — equivalent to omitting `<lawful-intercept>` entirely.

### 2.8 `media` — MRFP media, PRBT, announcements, ringback

`cfg_param` rows under `section='media'`, plus the `cfg_announcement` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `mode` | `local`\|`mrfp` | `local` | `local` uses FreeSWITCH media; `mrfp` routes media through an external MRFP gateway. |
| `mrfp-gateway` | string | `""` | Sofia gateway for `mode="mrfp"`; unused in `local`. |
| `prbt-media-dir` | dir | `/opt/mmtel/prbt` | Base dir for personalised ringback `<media-code>.wav` files. |
| `hook-media-dir` | dir | value of `prbt-media-dir` | Root for files played by the hook action `PLAY_MEDIA_THEN_CONTINUE` (relative path, must exist, symlinks may not leave it). |
| `ringback.tone` | string | `""` | Network ringback/local-ringback tone (`tone_stream://` spec or file). Dotted name — see §2's flattening table. |
| `cfg_announcement (seq, id, file)` | list | — | Named announcements (max 8 — hard error past that). `file` is a `tone_stream://` spec or a media file path. Referenced by `id` (e.g. from barring, ACR, STIR spam). |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('media', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('media', 'mode',           'local'),
  ('media', 'prbt-media-dir', '/opt/mmtel/prbt'),
  ('media', 'ringback.tone',  'tone_stream://%(2000,4000,440,480)');
INSERT INTO cfg_announcement (seq, id, file) VALUES
  (1, 'barred',      'tone_stream://%(600,0,480,620);loops=2'),
  (2, 'acr',         'tone_stream://%(600,0,440,480);loops=2'),
  (3, 'busy',        'tone_stream://%(500,500,480,620);loops=2'),
  (4, 'unavailable', 'tone_stream://%(600,0,440);loops=2');
```
> Announcement IDs `barred`, `acr`, `busy`, `unavailable` are the ones referenced by
> the supplementary-service logic; `spam` (below) is referenced by STIR.

#### Where media files come from, and what confines them

mod_mmtel has no single `sound-root` setting. Instead each source of media has its own rule, depending on who
controls the value:

| Source | Who controls the value | What the module enforces | Your responsibility |
|---|---|---|---|
| **PRBT media-code** (`<personal-ringback>` in the subscriber profile) | the subscriber / self-care portal, so treat as untrusted | Accepted only as a `tone_stream://` URI, or as a bare code of `A-Z a-z 0-9 . _ -` with no `/` and no `..`, which resolves to `<prbt-media-dir>/<code>.wav`. `prbt-media-dir` therefore **is the sound root for PRBT**. Everything else (`http://`, `shout://`, `shell_stream://`, absolute or relative paths) is rejected, logged as `MM_PRBT reject … unsafe`, and the call falls back to default ringback. | Keep `prbt-media-dir` a dedicated directory. The check is on the code, not on the file system: a symlink inside the directory that points elsewhere will be followed, so do not create any. |
| **Announcements** (`cfg_announcement.file`) and **`ringback.tone`** | the operator (configuration database) | Used as written: a `tone_stream://` spec or any file path/scheme FreeSWITCH understands. No containment is applied because the value is trusted configuration. | Restrict write access to `cfg_announcement` / `cfg_param` (portal accounts, database file), and keep announcement files in a dedicated directory. |
| **Hook `play_media_then_continue` target** | the external hook handler (HTTP) | Confined: a `tone_stream://` URI, or a path **relative** to `hook-media-dir` (default: `prbt-media-dir`) that exists and, after symlink resolution, lies inside it. Other schemes (`http://`, `shell_stream://`, `file_string://`), absolute paths, `..`, and `$ { } \` ' "` / whitespace are refused and logged as `MM_HOOK PLAY_MEDIA … refused`; the pipeline then continues without playback. | Keep `hook-media-dir` a directory holding only announcement files. Still authenticate the hook endpoint and use TLS. See [HOOK_HANDLER_GUIDE.md](HOOK_HANDLER_GUIDE.md). |
| **Recording/sink directories** (`media-sink-dir`, `lawful-intercept` sinks) | the operator | Write-only targets named by configuration. | Dedicated directories writable only by the FreeSWITCH user. |

Rule of thumb: values a *subscriber or caller* can influence are validated by the module; values only an *operator
or trusted handler* can set are used as given, so protect the places where they are set.

### 2.9 `conference` — ad-hoc conferencing (CONF)

`cfg_param` rows under `section='conference'`.

| Param | Type | Default | Purpose |
|-------|------|---------|---------|
| `factory-uri-match` | PCRE | `""` | Pattern matched against the Request-URI to detect a conference-factory invite. |
| `room-prefix` | string | `mmtel-adhoc-` | Prefix for auto-created ad-hoc conference room names. |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('conference', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('conference', 'factory-uri-match', '^(sip:)?conf-factory@'),
  ('conference', 'room-prefix',       'mmtel-adhoc-');
```

### 2.10 `identity` — wildcard IMPU + LNP/ENUM resolution (SP6)

`cfg_param` rows under `section='identity'` (dotted `resolve.*` / `lnp.*` /
`enum.*` names — see §2's flattening table), plus three list tables:
`cfg_wildcard`, `cfg_lnp_map`, `cfg_enum_map`.

**`cfg_wildcard`** — collapse a range of public IDs onto one canonical profile
IMPU (e.g. enterprise ranges). Max 32 — hard error past that.

| `cfg_wildcard` column | Purpose |
|------------------------|---------|
| `match_expr` | PCRE (validated) matched against the IMPU. |
| `impu` | Canonical profile IMPU to fetch the shared profile under. |

**`resolve.*`** — number resolution.

| Param | Purpose |
|-------|---------|
| `resolve.mode` | `local` (default) or `external` (seam stub). |
| `resolve.external-gateway` | Gateway for external resolution (parsed, unused by the local renderer). |
| `lnp.enabled`, `lnp.trigger-categories`, `lnp.trigger-prefix` | Local Number Portability. `lnp.enabled` toggles it; a lookup is **triggered** when the number's category is in the comma-list `trigger-categories` **or** the number starts with `trigger-prefix` (if both empty, always triggers). |
| `cfg_lnp_map (seq, e164, rn)` | Static E.164 → routing-number map (max 64 — hard error past that). |
| `enum.enabled`, `enum.trigger-categories`, `enum.trigger-prefix` | ENUM resolution, same trigger semantics as LNP. |
| `cfg_enum_map (seq, e164, uri)` | Static E.164 → SIP URI map (max 64 — hard error past that). |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('identity', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('identity', 'resolve.mode',            'local'),
  ('identity', 'lnp.enabled',             'true'),
  ('identity', 'lnp.trigger-categories',  'national'),
  ('identity', 'enum.enabled',            'true'),
  ('identity', 'enum.trigger-categories', 'international');
INSERT INTO cfg_wildcard (seq, match_expr, impu) VALUES
  (1, '^sip:\+91119\d{4}@', 'sip:enterprise-acme@ims.test');
INSERT INTO cfg_lnp_map (seq, e164, rn) VALUES
  (1, '+919876543210', '+911150042042');
INSERT INTO cfg_enum_map (seq, e164, uri) VALUES
  (1, '+16502530000', 'sip:+16502530000@carrier.example;user=phone');
```

### 2.11 `stir` — STIR/SHAKEN (SP8)

`cfg_param` rows under `section='stir'` (dotted `as.*` / `vs.*` / `spam.*`
names — see §2's flattening table), plus the `cfg_stir_cert` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `mode` | `local`\|`external` | `local` | `external` is a seam stub. |
| `cert-cache-ttl` | int (s) | `3600` | Redis TTL for resolved verification certs. |
| **`as.*`** — STI-AS (signing) | | | |
| `as.enabled` | bool | `false` | Enable outbound Identity-header signing. |
| `as.attest` | `A`\|`B`\|`C` | `A` | Attestation level placed in the PASSporT. |
| `as.signing-key` | path | — | PEM EC P-256 private key. If it can't be loaded, signing is disabled (warning logged) even when `as.enabled`. |
| `as.x5u` | URL | — | Cert URL advertised in the Identity header. |
| **`vs.*`** — STI-VS (verification) | | | |
| `vs.enabled` | bool | `false` | Enable inbound Identity verification. |
| `vs.iat-freshness` | int (s) | `60` | Max accepted PASSporT age. |
| `vs.trust-store` | dir | — | Directory of trusted STI-CA root PEMs. If enabled with **no** trust-store, only operator-pinned `cfg_stir_cert` entries are trusted (no chain validation; cert cache disabled — warning logged). |
| `cfg_stir_cert (seq, x5u, file)` | list | — | Operator-pinned cert by URL (max 8 — hard error past that). |
| **`spam.*`** — reputation action | | | |
| `spam.threshold` | int 0–100 | `0` | Spam-score threshold to act on. |
| `spam.action` | `voicemail`\|`announce` | *(none)* | Action when score ≥ threshold. **No default** — unlike the rest of this table, an absent `spam.action` row is the switch: it is what the loader tests to decide whether the spam gate is configured at all, so a missing row disables the spam gate outright even if `spam.threshold` is set. |
| `spam.target` | URI | — | Voicemail URI (`spam.action="voicemail"`). |
| `spam.announce-id` | string | — | Announcement ID (`spam.action="announce"`), references `cfg_announcement.id`. |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('stir', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('stir', 'mode',              'local'),
  ('stir', 'cert-cache-ttl',    '3600'),
  ('stir', 'as.enabled',        'true'),
  ('stir', 'as.attest',         'A'),
  ('stir', 'as.signing-key',    '/etc/mmtel/stir/leaf.key'),
  ('stir', 'as.x5u',            'https://cert.operator.net/leaf.pem'),
  ('stir', 'vs.enabled',        'true'),
  ('stir', 'vs.trust-store',    '/etc/mmtel/stir/ca_dir'),
  ('stir', 'vs.iat-freshness',  '60'),
  ('stir', 'spam.threshold',    '75'),
  ('stir', 'spam.action',       'voicemail'),
  ('stir', 'spam.target',       'sip:vm@ims.test'),
  ('stir', 'spam.announce-id',  'spam');
INSERT INTO cfg_stir_cert (seq, x5u, file) VALUES
  (1, 'https://cert.operator.net/leaf.pem', '/etc/mmtel/stir/leaf.pem');
```

### 2.12 `im-ssf` — IM-SSF CAMEL trigger hook (SP11)

`cfg_param` rows under `section='im-ssf'`, plus the `cfg_imssf_trigger` list table.

| Param / table | Type | Default | Purpose |
|---------------|------|---------|---------|
| `enabled` | bool | `false` | Master switch for IM-SSF detection-point emission. |
| `require-subscription` | bool | `false` | If `true`, only emit when the subscriber profile carries `camel-subscription-info`. |
| `cfg_imssf_trigger (dp)` | list | — | Arm a detection point: `setup`\|`answer`\|`disconnect`\|`ss`. One row per DP to arm; `dp` is the table's primary key, so it naturally bounds to the 4 known values — a `dp` outside that set is not rejected, just silently ignored (see §2's caps table). |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('im-ssf', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('im-ssf', 'enabled',              'true'),
  ('im-ssf', 'require-subscription', 'false');
INSERT INTO cfg_imssf_trigger (dp) VALUES ('setup'), ('answer'), ('disconnect'), ('ss');
```

### 2.13 `registration` — multi-device registration (SP-reg)

`cfg_param` rows under `section='registration'`.

| Param | Type | Default | Purpose |
|-------|------|---------|---------|
| `reg-default-expires` | int (s) | `3600` | Fallback expiry when a REGISTER omits the expires value. |
| `dialog-count-ttl` | int (s) | `14400` | Self-heal ceiling for the per-subscriber active-dialog counter in Redis (guards against a missed decrement leaking count). |

```sql
INSERT INTO cfg_section (section, enabled) VALUES ('registration', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('registration', 'reg-default-expires', '3600'),
  ('registration', 'dialog-count-ttl',    '14400');
```

### 2.14 Migrating from XML

Use [`tools/cfg_convert.py`](../tools/cfg_convert.py) to convert a legacy,
fully-XML `mmtel.conf` (all sections in `mmtel.conf`, the pre-Task-1 shape) in
one pass: SQL to stdout, a reduced bootstrap-stub `mmtel.conf` to stderr.

```sh
python3 tools/cfg_convert.py docs/samples/mmtel-legacy-full.xml > cfg.sql 2> mmtel.conf.new
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_schema.sql
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < cfg.sql
```

An unrecognised top-level element aborts the run with no output — matching
`tools/na_convert.py`'s "refuse rather than silently drop a section" policy
(§2.3.2). Document order becomes `seq`: sections whose lookup is first-match
(`roaming`, `identity` wildcards) preserve the XML's element order as the
migrated `seq` values, since that order **is** the routing/matching policy.

See [`docs/samples/mmtel-legacy-full.xml`](samples/mmtel-legacy-full.xml) for
an example of the full legacy XML format this tool consumes.

### 2.15 `hook` — external policy hook

`cfg_param` rows under `section='hook'` (three module-wide scalars), plus a
dedicated `cfg_hook` table — one row per interception point, keyed by
`point`. There is no XML equivalent to migrate from: this feature landed
after the DB-config split, so it is DB-native from day one.

Not all of this repoints live. Per-point fields (`url`, `enabled`,
`timeout_ms`, `connect_timeout_ms`, `fail_policy`, `fail_code`,
`header_allowlist`, `vendor`, `max_response_bytes`) repoint live via `mmtel
reload` — they are read fresh from the generation on every hook invocation.
Module-wide `breaker_threshold`, `breaker_cooldown_secs`, `pool-size`, and
`worker-threads` are read once at module load and require restarting the
module (`unload mod_mmtel` / `load mod_mmtel`, or a FreeSWITCH restart) to
change.

**Module-wide scalars** (`cfg_param`, `section='hook'`):

| Param | Type | Default | Purpose |
|-------|------|---------|---------|
| `pool-size` | int | `16` | Size of the pre-initialised libcurl easy-handle pool, shared via one `CURLSH` with connection reuse — needed to have any chance of hitting the warm-path latency budget below. |
| `worker-threads` | int | `4` | Threads in the `mm_hook` async worker pool that services `ON_RESPONSE`/`POST_DIAL`. |
| `queue-depth` | int | `1024` | Bound on the async dispatch queue. A full queue drops the request and increments a counter rather than blocking the shared FreeSWITCH event thread — shedding async policy load is always preferable to stalling call processing. |
| `media-sink-dir` | string | `""` | Directory for `MODIFY_SDP` media taps, written as `<dir>/<token>-<uuid>.wav`. Empty (the default) leaves the tap inert: the action still validates and still forces the full-media anchor, but no recording starts and the gap is logged. Hot-reloadable. |

**`cfg_hook`** — one row per hook point (`point` ∈ `ON_INVITE`, `PRE_ROUTING`,
`PRE_ANSWER`, `ON_RESPONSE`, `POST_DIAL` — the same names the C
`mm_hook_point_t` enum and the JSON `hook_point` field use). **Absent or
`enabled=0` rows leave that point completely inert.**

| Column | Type | Default | Purpose |
|--------|------|---------|---------|
| `point` | text (PK) | — | Which pipeline point this row configures. |
| `enabled` | int | `0` | Master switch for this point. |
| `driver` | text | `http` | `http` (libcurl) or `none`. A `grpc` slot is reserved in the driver vtable but unimplemented in v1 — see [`proto/mmtel_hook.proto`](../proto/mmtel_hook.proto). |
| `url` | text | `''` | Handler endpoint. Operator-configured only — never derived from call or profile content (this is what keeps the SSRF surface closed; see design spec §9). |
| `vendor` | text | `STANDARD_3GPP` | Sent verbatim in the request's `user_data.vendor` field. A configuration value, not sniffed from the XML — mod_mmtel makes no claim about content it does not parse. |
| `timeout_ms` | int | `50` | **A safety cap, not the latency target.** See the note below. |
| `connect_timeout_ms` | int | `20` | TCP-connect ceiling for a cold connection. |
| `fail_policy` | text | `open` | `open` (`FAIL_OPEN`: proceed as if no plan) or `closed` (`FAIL_CLOSED`: reject with `fail_code`). |
| `fail_code` | int | `500` | SIP response code used when `fail_policy=closed` and the hook fails or times out. |
| `header_allowlist` | text | `From,To,P-Asserted-Identity,Privacy` | Comma-separated allow-list of headers forwarded in the request. Bounds the payload and keeps PII out by default — the request carries *only* these headers, never every header on the channel. |
| `breaker_threshold` | int | `5` | Consecutive failures before the circuit breaker opens (`0` disables the breaker). |
| `breaker_cooldown_secs` | int | `30` | How long the breaker stays open before admitting one probe request. |
| `max_response_bytes` | int | `65536` | Hard cap enforced in the curl write callback — a handler returning an unbounded body cannot exhaust module memory. |

```sql
INSERT INTO cfg_hook (point, enabled, driver, url, vendor, timeout_ms,
                       connect_timeout_ms, fail_policy, fail_code,
                       header_allowlist, breaker_threshold,
                       breaker_cooldown_secs, max_response_bytes) VALUES
  ('PRE_ROUTING', 1, 'http', 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT',
   50, 20, 'open', 500, 'From,To,P-Asserted-Identity,Privacy', 5, 30, 65536);
INSERT INTO cfg_param (section, name, value) VALUES
  ('hook', 'pool-size',      '16'),
  ('hook', 'worker-threads', '4'),
  ('hook', 'queue-depth',    '1024'),
  ('hook', 'media-sink-dir', '/var/lib/mmtel/hook-taps');
```

**`timeout_ms` is a safety cap, not the latency target.** The 5–10ms figure
sometimes quoted for this feature is a same-rack, keepalive-warm, non-TLS
expectation — reachable only once a call's request reuses a pooled
connection instead of paying DNS + TCP connect + TLS on the first packet.
`timeout_ms` (default 50ms) is the ceiling that must accommodate an
occasional cold connect (`connect_timeout_ms`, default 20ms) plus request
and response; it is not achievable across a WAN, with per-call TLS
negotiation, or with a handler that itself makes blocking downstream calls.
`mmtel status` reports observed `avg_ms`/`max_ms` per hook point precisely so
this is measured, not assumed.

**A generation is rejected at load when `timeout_ms < connect_timeout_ms`** —
that combination guarantees any call needing a fresh connection fails, so
`mm_config_load_and_swap()` refuses the generation the same way
`mm_cfg_list_cap()` refuses one with an over-cap list, rather than silently
loading a hook that can never succeed on a cold connection.

With no `cfg_hook` rows enabled, the feature is fully inert and mod_mmtel
behaves exactly as it does without this table. See
[FEATURES.md §3.24](FEATURES.md#324-external-policy-hooks) for the request/
response contract and the action catalogue, and
[`proto/mmtel_hook.proto`](../proto/mmtel_hook.proto) for the normative
schema (not compiled into this build).

---

## 3. `diameter.conf` reference (mod_diameter)

mod_mmtel uses mod_diameter for two Diameter interfaces:

- **Sh** (application id `16777217`, vendor `10415`) — subscriber-profile lookup from the HSS (`UDR`).
- **Ro** (application id `4`) — online charging to the OCS (`CCR`).

The dependency is indirect: mod_mmtel builds channel variables and calls the
`diameter_request` application; the AVP mapping lives in `diameter.conf`.
Config is parsed in [`dm_config.c`](../../mod_diameter/src/dm_config.c). Root
element: `<configuration name="diameter.conf">`.

### 3.1 `<settings>`

| `<param>` | Type | Default | Purpose |
|-----------|------|---------|---------|
| `freediameter-config` | path | *(none)* | Path to the freeDiameter core config (`freeDiameter.conf`) — identity, realm, TLS, peers. |
| `default-timeout-ms` | int (ms) | `5000` | Default request timeout for a Diameter transaction. |

The freeDiameter core config (peers/identity/TLS) is a **separate file**
referenced here — see freeDiameter documentation for its format.

### 3.2 `<dictionary>` — custom AVP definitions

Each `<define>` registers an AVP that isn't in a loaded freeDiameter
dictionary extension. If the dictionary already knows the AVP, the definition
is skipped (dictionary wins).

| `<define>` attr | Required | Purpose |
|-----------------|----------|---------|
| `name` | yes | AVP name (used to reference it in `<avp>`). |
| `code` | yes | AVP code. |
| `vendor-id` | no | Vendor id (e.g. `10415` for 3GPP); omit for base AVPs. |
| `base-type` | yes | One of `octetstring`, `integer32`, `integer64`, `unsigned32`, `unsigned64`, `float32`, `float64`, `grouped`. |

```xml
<dictionary>
  <define name="User-Identity"   code="700" vendor-id="10415" base-type="grouped"/>
  <define name="MSISDN"          code="701" vendor-id="10415" base-type="octetstring"/>
  <define name="Data-Reference"  code="703" vendor-id="10415" base-type="integer32"/>
  <define name="Public-Identity" code="601" vendor-id="10415" base-type="octetstring"/>
</dictionary>
```

### 3.3 `<applications>` — per-application command templates

Each `<application>` declares a Diameter application and the commands
mod_mmtel issues; each `<command>` is a template whose `<avp>` children are
filled at runtime.

| `<application>` attr | Required | Purpose |
|----------------------|----------|---------|
| `id` | yes | Diameter application id (`16777217` = Sh, `4` = Ro). |
| `name` | yes | Name referenced by `diameter_request app=<name>`. |
| `vendor-id` | no | Vendor id (`10415` for Sh); omit for Ro. |
| `dest-realm` | yes | Destination realm the request is routed to. |

| `<command>` attr | Required | Purpose |
|------------------|----------|---------|
| `code` | yes | Command code (`306` UDR, `272` CCR, `309` PNR). |
| `name` | yes | Name referenced by `diameter_request command=<name>`. |

**`<avp>`** children (recursive for grouped AVPs):

| `<avp>` attr | Purpose |
|--------------|---------|
| `name` | AVP name (must exist in the dictionary — via `<define>` or an extension). |
| `source` | `var` (value = channel-variable name) or `const` (value = literal). Required for **leaf** AVPs. |
| `value` | Channel-var name (`source="var"`) or literal (`source="const"`). |
| `mandatory` | `true`/`false` — set the M-bit. |

- A leaf AVP **must** have `source` and `value`.
- An AVP with child `<avp>` elements **must** be `grouped` in the dictionary.

```xml
<applications>
  <application id="16777217" name="Sh" vendor-id="10415" dest-realm="mmtel.test">
    <command code="306" name="UDR">
      <avp name="User-Identity" mandatory="true">
        <avp name="Public-Identity" source="var" value="sip_to_uri" mandatory="true"/>
      </avp>
      <avp name="Data-Reference"      source="const" value="0" mandatory="true"/>
      <avp name="Auth-Session-State"  source="const" value="1" mandatory="true"/>
    </command>
    <command code="309" name="PNR"/>
  </application>

  <application id="4" name="Ro" dest-realm="mmtel.test">
    <command code="272" name="CCR">
      <avp name="Service-Context-Id" source="const" value="32260@3gpp.org" mandatory="true"/>
      <avp name="CC-Request-Type"    source="var"   value="cc_request_type" mandatory="true"/>
      <avp name="CC-Request-Number"  source="var"   value="cc_request_number" mandatory="true"/>
      <avp name="Subscription-Id">
        <avp name="Subscription-Id-Type" source="const" value="0"/>
        <avp name="Subscription-Id-Data" source="var"   value="caller_id_number"/>
      </avp>
    </command>
  </application>
</applications>
```

Runtime results land in channel variables: `${diameter_result}`,
`${diameter_result_code}`, and `${diameter_avp_<AvpName>}` (grouped AVPs use
`_`-joined paths, e.g.
`${diameter_avp_Multiple-Services-Credit-Control_Granted-Service-Unit_CC-Time}`).

---

## 4. Reload & validation checklist

**Database configuration** (everything except `mmtel.conf`'s bootstrap stub):

1. Change the rows **and** bump `cfg_config.revision` in one transaction (the
   portal does this for you).
2. Wait up to `poll-interval` seconds, or run `fs_cli -x "mmtel cfg-sync"`
   (reloads only if the revision rose) / `fs_cli -x "mmtel reload"` (forces).
3. Check `fs_cli -x "mmtel status"` (`config: revision=…`, `sync: … last-error=…`)
   and the log:
   - `mmtel: configuration reloaded, revision A -> B` → applied.
   - `-ERR … kept previous config` / `mmtel: sync failed …` → the **old**
     config is still live; fix the data and bump the revision again.
4. Common failure causes: missing `scscf-gateway`, a list table over its cap,
   a bad PCRE in a `cfg_wildcard` row or a number-analysis rule, an invalid
   `cfg_hook` row, or an unreachable number-analysis database (every config
   reload rebuilds the number-analysis index too).

Full walk-through: [DB_CONFIGURATION.md](DB_CONFIGURATION.md).

**`mmtel.conf` bootstrap stub and `diameter.conf`** (XML):

1. Edit the file, then `reloadxml` in `fs_cli`.
2. `mmtel reload` re-reads the stub's DSNs and poll/debounce values; Redis
   settings, `<ha>` and the sync channel need a module restart.
3. `diameter.conf` changes: `reload mod_diameter`.

---

## 5. Full sample files

- [`samples/mmtel.conf.xml`](samples/mmtel.conf.xml) — the bootstrap stub (redis-*, `<ha>`, `<config>`, `<number-analysis>`), commented.
- [`samples/diameter.conf.xml`](samples/diameter.conf.xml) — Sh + Ro, commented.
- [`samples/mmtel-legacy-full.xml`](samples/mmtel-legacy-full.xml) — legacy, fully-XML `mmtel.conf`, for migration reference only.
- [`samples/mmtel-number-analysis-legacy.xml`](samples/mmtel-number-analysis-legacy.xml) — legacy `<number-analysis>` XML, for migration reference only.
- [`../sql/cfg_schema.sql`](../sql/cfg_schema.sql) — module-configuration DB schema.
- [`../sql/cfg_sample.sql`](../sql/cfg_sample.sql) — populated sample DB, equivalent to `mmtel-legacy-full.xml` minus the bootstrap block.
- [`../tools/cfg_convert.py`](../tools/cfg_convert.py) — XML-to-DB migration tool (module configuration).
- [`../sql/na_schema.sql`](../sql/na_schema.sql) — number-analysis DB schema.
- [`../sql/na_sample.sql`](../sql/na_sample.sql) — populated sample DB matching the legacy XML fixture.
- [`../tools/na_convert.py`](../tools/na_convert.py) — XML-to-DB migration tool (number analysis).
