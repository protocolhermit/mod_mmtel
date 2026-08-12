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

mod_mmtel reads **`mmtel.conf`** from the FreeSWITCH `autoload_configs`
directory (i.e. a `<configuration name="mmtel.conf">` block, usually pulled in
by `X-PRE-PROCESS` include). mod_diameter reads **`diameter.conf`** the same
way.

Key behaviours implemented in [`mm_config.c`](../src/mm_config.c):

| Behaviour | Detail |
|-----------|--------|
| **Build-then-swap reload** | On load the whole config is parsed into a new "generation" and only swapped in atomically once it validates. A bad reload leaves the running config untouched. |
| **Redis last-good cache** | After a successful load the serialized XML is cached in Redis (`<prefix>:config:xml`). If `mmtel.conf` is missing **at startup**, the last-good copy is loaded from Redis and a warning is logged. |
| **Required parameter** | `scscf-gateway` is mandatory. If it is empty the load **fails** (module refuses to start / reload is rejected). |
| **Reload command** | `reload mod_mmtel` (or the FreeSWITCH `reloadxml` + module reload flow) re-runs the parse-and-swap. |

### Redis connection is bootstrapped separately

The Redis client is initialised **before** the main config parse (see
[`mod_mmtel.c`](../src/mod_mmtel.c)), reading only the Redis params and the
`<ha>` block. These five Redis params can also be overridden by environment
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

## 2. `mmtel.conf` reference

The root element is `<configuration name="mmtel.conf">`. Its children are the
sections below. Only `<settings>` (with `scscf-gateway`) is required; every
other section is optional and inert when absent.

### 2.1 `<settings>` — core parameters

Each is a `<param name="..." value="..."/>`.

| Param | Type | Default | Purpose |
|-------|------|---------|---------|
| `scscf-gateway` | string | *(none — required)* | **Required.** Sofia gateway name used to route the leg back to the S-CSCF after MMTel processing. |
| `profile-cache-ttl` | int (s) | `300` | TTL for a subscriber profile cached in Redis after an Sh fetch. |
| `max-diversions` | int | `5` | Max chained call-diversion (CDIV) hops before the loop is broken (loop-prevention per TS 24.604). |
| `no-reply-timer` | int (s) | `20` | No-reply timeout for CFNR / no-answer forwarding. |
| `on-hss-failure` | `continue` \| `reject` | `continue` | What to do when the subscriber profile cannot be fetched. `continue` = proceed with an empty profile; `reject` = fail the session. Overridable per-call via channel var `mmtel_on_hss_failure`. |
| `on-ocs-failure` | `terminate` \| `continue` | `terminate` | What to do when Ro online charging (OCS) is unreachable/denied. `terminate` = drop the call; `continue` = allow it through. Overridable per-call via `mmtel_on_ocs_failure`. |
| `default-domain` | string | `ims.test` | Home domain appended when a bare user needs a full SIP URI. |
| `redis-host` | string | `127.0.0.1` | Redis host (state, profile cache, config cache). |
| `redis-port` | int | `6379` | Redis port. |
| `redis-timeout-ms` | int | `100` | Per-operation Redis timeout in ms. |
| `redis-pool-size` | int | `8` | Redis connection-pool size. |
| `redis-key-prefix` | string | `mmtel` | Prefix for all Redis keys this node writes. Use distinct prefixes to share one Redis across environments. |
| `stn-sr` | string | `""` | SRVCC: the Request-URI the MSC targets for Session Transfer (STN-SR). Empty disables SRVCC anchoring. |
| `reverse-stn` | string | `""` | Reverse SRVCC: the Request-URI that triggers a CS->PS handover back to VoLTE. Empty disables reverse-SRVCC anchoring. |
| `e-stn-sr` | string | `""` | Emergency SRVCC (EATF): the Request-URI that triggers a PS->CS handover for an emergency call. Only honoured when `eatf=true`; otherwise inert. |
| `eatf` | bool | `false` | Deploys this node as an EATF (Emergency Access Transfer Function). Gates `e-stn-sr` — set `true` on nodes that serve emergency-SRVCC handovers. |
| `node-id` | string | `fs-node-1` | This node's identity, stored in the Redis anchor owner-pointer (SCC-AS B2BUA / HA). Must be **unique per node**. |
| `anchor-media-mode` | `full` \| `proxy` | `full` | Media-anchor mode for the SCC-AS B2BUA. `full` = anchor media (supported); `proxy` is rejected/hibernated in this build — leave `full`. |

**Examples**

Minimal viable settings:
```xml
<settings>
  <param name="scscf-gateway" value="scscf"/>
</settings>
```

Production, sharing a Redis cluster front-end across two POPs with distinct keys:
```xml
<settings>
  <param name="scscf-gateway" value="scscf-pop1"/>
  <param name="node-id"       value="fs-pop1-node-3"/>
  <param name="redis-host"    value="10.20.0.10"/>
  <param name="redis-port"    value="6379"/>
  <param name="redis-key-prefix" value="mmtel-pop1"/>
  <param name="on-hss-failure"   value="reject"/>   <!-- strict: no profile, no call -->
  <param name="on-ocs-failure"   value="terminate"/>
  <param name="default-domain"   value="ims.operator.net"/>
</settings>
```

#### 2.1.1 SRVCC variants — `stn-sr` / `reverse-stn` / `e-stn-sr` / `eatf`

All four live in `<settings>` alongside the other core params (2.1).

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
| `debounce-ms` | int (ms) | `1000` | Collapse a burst of invalidation signals into one rebuild. A signal (poll or pub/sub) arms a timer; subsequent signals within the window extend it. The rebuild fires once the window expires. |
| `channel` | string | `mmtel:na:invalidate` | Redis pub/sub channel the sync thread subscribes to. Provisioning publishes to this channel after a DB commit to cut rebuild latency from `poll-interval` seconds to `debounce-ms` milliseconds. |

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
`na_config.revision` and optionally publish a message to the configured
channel (payload is ignored — it is treated as a hint only):

```sh
redis-cli publish mmtel:na:invalidate <new-revision>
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
| `na_plan_rule` | One rule per row: `direction` (0=both, 1=calling, 2=called), `match_mode` (2=plain regex, 3=substitute), `match_expr`, `replace_tpl`, `category`, `priority`, `seq`. Rules are evaluated `priority DESC, seq ASC`; first match wins. |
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

### 2.4 `<emergency>` — emergency sessions (SP7)

Attributes on `<emergency>`, plus `<number>` children.

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `service-urn-prefix` | string | `urn:service:sos` | URN prefix recognised as an emergency request. |
| `upstream-marker-var` | string | `""` | Channel variable set upstream to force emergency treatment (e.g. `sip_h_P-Emergency`). Empty = disabled. |
| `charge` | `true`\|`false` | `false` | Whether to run Ro charging for emergency sessions. Default is **un-charged**. |
| `<number>digits</number>` | list | — | Dialled emergency numbers (max 16), e.g. `112`, `911`, `999`. |

```xml
<emergency service-urn-prefix="urn:service:sos"
           upstream-marker-var="sip_h_P-Emergency" charge="false">
  <number>112</number>
  <number>911</number>
  <number>999</number>
</emergency>
```

### 2.5 `<priority>` — MPS / priority service (SP7)

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `bypass-barring` | `true`\|`false` | `true` | Whether MPS (Multimedia Priority Service) calls bypass call-barring. |
| `bypass-charging-deny` | `true`\|`false` | `false` | Whether an MPS call is exempted from a charging-driven hangup when the OCS is unreachable or a CCR fails (3GPP Rel-18 TS 24.173 CR 0150). Never bypasses an explicit `4012` (real credit-limit-reached) from a reachable OCS. |
| `<namespace name=.../>` | list | — | Whitelist of accepted `Resource-Priority` namespaces (max 8), e.g. `wps`, `ets`, `q735`. |

```xml
<priority bypass-barring="true" bypass-charging-deny="true">
  <namespace name="wps"/>
  <namespace name="ets"/>
</priority>
```

### 2.6 `<roaming>` — roaming / LBO / TRF (SP9)

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `mode` | `local`\|`external` | `local` | `external` is a seam stub in this build; use `local`. |
| `home-network-id` | string | `""` | Home PLMN identifier (reported in SP9 flows). |
| `default-policy` | `home`\|`lbo`\|`trf` | `home` | Policy when no `<visited>` entry matches. |
| `<visited>` | `match`, `policy`, `route`, `anchor` | — | Per-visited-network rule (max 32). `match` (required) matches the visited network; `policy` = `home`/`lbo`/`trf`; `route` = sofia route for break-out; `anchor="true"` keeps media anchored (TRF). |

- **LBO** (Local Break-Out): route media/signalling locally in the visited network.
- **TRF** (Transit & Roaming Function): anchor the call back for supplementary services.

```xml
<roaming mode="local" home-network-id="ims.homeplmn.example" default-policy="home">
  <visited match="visitedplmn-a.example" policy="lbo"
           route="sofia/gateway/vplmn-a-brk/"/>
  <visited match="visitedplmn-b.example" policy="trf"
           route="sofia/gateway/vplmn-b-trf/" anchor="true"/>
</roaming>
```

### 2.7 `<lawful-intercept>` — LI X1/X2/X3 (SP10)

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `mode` | `local`\|`external` | `local` | `local` writes IRI/CC to sink dirs (proof/testing); `external` targets a real LIG (stub in this build). |
| `<param name="iri-sink">` | dir | `""` | X2 (IRI) sink directory (local mode). |
| `<param name="cc-sink">` | dir | `""` | X3 (content-of-communication) sink directory (local mode). |
| `<endpoint>` | `name`, `x2`, `x3` | — | Named delivery endpoint topology (max 8); config-only descriptor of X2/X3 targets. |

```xml
<lawful-intercept mode="local">
  <param name="iri-sink" value="/var/lib/mmtel/li/iri"/>
  <param name="cc-sink"  value="/var/lib/mmtel/li/cc"/>
  <endpoint name="lig-1" x2="sip:x2@lig.secure.example"
                         x3="sip:x3@lig.secure.example"/>
</lawful-intercept>
```
> Omit this section entirely to leave LI inert.

### 2.8 `<media>` — MRFP media, PRBT, announcements, ringback

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `mode` (attr) | `local`\|`mrfp` | `local` | `local` uses FreeSWITCH media; `mrfp` routes media through an external MRFP gateway. |
| `<param name="mrfp-gateway">` | string | `""` | Sofia gateway for `mode="mrfp"`; unused in `local`. |
| `<param name="prbt-media-dir">` | dir | `/opt/mmtel/prbt` | Base dir for personalised ringback `<media-code>.wav` files. |
| `<announcements><announce id= file=/>` | list | — | Named announcements (max 8). `file` is a `tone_stream://` spec or a media file path. Referenced by `id` (e.g. from barring, ACR, STIR spam). |
| `<ringback tone=.../>` | string | `""` | Network ringback/local-ringback tone (`tone_stream://` spec or file). |

```xml
<media mode="local">
  <param name="prbt-media-dir" value="/opt/mmtel/prbt"/>
  <announcements>
    <announce id="barred"      file="tone_stream://%(600,0,480,620);loops=2"/>
    <announce id="acr"         file="tone_stream://%(600,0,440,480);loops=2"/>
    <announce id="busy"        file="tone_stream://%(500,500,480,620);loops=2"/>
    <announce id="unavailable" file="tone_stream://%(600,0,440);loops=2"/>
  </announcements>
  <ringback tone="tone_stream://%(2000,4000,440,480)"/>
</media>
```
> Announcement IDs `barred`, `acr`, `busy`, `unavailable` are the ones referenced by
> the supplementary-service logic; `spam` (below) is referenced by STIR.

### 2.9 `<conference>` — ad-hoc conferencing (CONF)

| Attribute / element | Type | Default | Purpose |
|---------------------|------|---------|---------|
| `factory-uri-match` (attr) | PCRE | `""` | Pattern matched against the Request-URI to detect a conference-factory invite. |
| `<param name="room-prefix">` | string | `mmtel-adhoc-` | Prefix for auto-created ad-hoc conference room names. |

```xml
<conference factory-uri-match="^(sip:)?conf-factory@">
  <param name="room-prefix" value="mmtel-adhoc-"/>
</conference>
```

### 2.10 `<identity>` — wildcard IMPU + LNP/ENUM resolution (SP6)

Three parts: wildcard-IMPU canonicalisation, and `<lnp>`/`<enum>` resolution.

**`<wildcards>`** — collapse a range of public IDs onto one canonical profile
IMPU (e.g. enterprise ranges). Max 32.

| `<wildcard>` attr | Purpose |
|-------------------|---------|
| `match` | PCRE (validated) matched against the IMPU. |
| `impu` | Canonical profile IMPU to fetch the shared profile under. |

**`<resolve mode="local">`** — number resolution.

| Element / attr | Purpose |
|----------------|---------|
| `mode` | `local` (default) or `external` (seam stub). |
| `<param name="external-gateway">` | Gateway for external resolution (parsed, unused by the local renderer). |
| `<lnp enabled= trigger-categories= trigger-prefix=>` | Local Number Portability. `enabled` toggles it; a lookup is **triggered** when the number's category is in the comma-list `trigger-categories` **or** the number starts with `trigger-prefix` (if both empty, always triggers). |
| `<lnp><map e164= rn=/>` | Static E.164 → routing-number map (max 64). |
| `<enum enabled= trigger-categories= trigger-prefix=>` | ENUM resolution, same trigger semantics as LNP. |
| `<enum><map e164= uri=/>` | Static E.164 → SIP URI map (max 64). |

```xml
<identity>
  <wildcards>
    <wildcard match="^sip:\+91119\d{4}@" impu="sip:enterprise-acme@ims.test"/>
  </wildcards>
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

### 2.11 `<stir>` — STIR/SHAKEN (SP8)

Attributes on `<stir>`, plus `<as>` (signing), `<vs>` (verification), `<spam>`.

| Element / attr | Type | Default | Purpose |
|----------------|------|---------|---------|
| `<stir mode=>` | `local`\|`external` | `local` | `external` is a seam stub. |
| `<param name="cert-cache-ttl">` | int (s) | `3600` | Redis TTL for resolved verification certs. |
| **`<as>`** — STI-AS (signing) | | | |
| `enabled` | bool | `false` | Enable outbound Identity-header signing. |
| `attest` | `A`\|`B`\|`C` | `A` | Attestation level placed in the PASSporT. |
| `signing-key` | path | — | PEM EC P-256 private key. If it can't be loaded, signing is disabled (warning logged) even when `enabled`. |
| `x5u` | URL | — | Cert URL advertised in the Identity header. |
| **`<vs>`** — STI-VS (verification) | | | |
| `enabled` | bool | `false` | Enable inbound Identity verification. |
| `iat-freshness` | int (s) | `60` | Max accepted PASSporT age. |
| `trust-store` | dir | — | Directory of trusted STI-CA root PEMs. If enabled with **no** trust-store, only operator-pinned `<cert>` entries are trusted (no chain validation; cert cache disabled — warning logged). |
| `<cert x5u= file=/>` | list | — | Operator-pinned cert by URL (max 8). |
| **`<spam>`** — reputation action | | | |
| `threshold` | int 0–100 | `0` | Spam-score threshold to act on. |
| `action` | `voicemail`\|`announce` | `voicemail` | Action when score ≥ threshold. |
| `target` | URI | — | Voicemail URI (`action="voicemail"`). |
| `announce-id` | string | — | Announcement ID (`action="announce"`), references `<media><announce>`. |

```xml
<stir mode="local">
  <param name="cert-cache-ttl" value="3600"/>
  <as enabled="true" attest="A"
      signing-key="/etc/mmtel/stir/leaf.key"
      x5u="https://cert.operator.net/leaf.pem"/>
  <vs enabled="true" trust-store="/etc/mmtel/stir/ca_dir" iat-freshness="60">
    <cert x5u="https://cert.operator.net/leaf.pem" file="/etc/mmtel/stir/leaf.pem"/>
  </vs>
  <spam threshold="75" action="voicemail" target="sip:vm@ims.test" announce-id="spam"/>
</stir>
```

### 2.12 `<im-ssf>` — IM-SSF CAMEL trigger hook (SP11)

| Element / attr | Type | Default | Purpose |
|----------------|------|---------|---------|
| `<im-ssf enabled=>` | bool | `false` | Master switch for IM-SSF detection-point emission. |
| `<trigger dp=>` | `setup`\|`answer`\|`disconnect`\|`ss` | — | Arm a detection point. Include one `<trigger>` per DP to arm. |
| `<param name="require-subscription">` | bool | `false` | If `true`, only emit when the subscriber profile carries `camel-subscription-info`. |

```xml
<im-ssf enabled="true">
  <trigger dp="setup"/>
  <trigger dp="answer"/>
  <trigger dp="disconnect"/>
  <trigger dp="ss"/>
  <param name="require-subscription" value="false"/>
</im-ssf>
```

### 2.13 `<registration>` — multi-device registration (SP-reg)

| `<param>` | Type | Default | Purpose |
|-----------|------|---------|---------|
| `reg-default-expires` | int (s) | `3600` | Fallback expiry when a REGISTER omits the expires value. |
| `dialog-count-ttl` | int (s) | `14400` | Self-heal ceiling for the per-subscriber active-dialog counter in Redis (guards against a missed decrement leaking count). |

```xml
<registration>
  <param name="reg-default-expires" value="3600"/>
  <param name="dialog-count-ttl"    value="14400"/>
</registration>
```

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

1. Edit `mmtel.conf` / `diameter.conf` (or the included XML).
2. `reloadxml` in `fs_cli`.
3. `reload mod_mmtel` (and/or `reload mod_diameter`).
4. Watch the log:
   - `mmtel: config load failed: <reason>` → the **old** config is still live; fix and retry.
   - Warnings (`extras ignored`, `no trust-store`, `cluster … no primary`) are non-fatal but worth checking.
5. Common failure causes: missing `scscf-gateway`, a bad PCRE in a `<rule>`/`<pani-rule>`/`<wildcard>`, an unopenable `<dn file=>`, or an `<avp>` referencing an AVP not in the dictionary.

---

## 5. Full sample files

- [`samples/mmtel.conf.xml`](samples/mmtel.conf.xml) — every section, commented.
- [`samples/diameter.conf.xml`](samples/diameter.conf.xml) — Sh + Ro, commented.
- [`samples/mmtel-number-analysis-legacy.xml`](samples/mmtel-number-analysis-legacy.xml) — legacy `<number-analysis>` XML, for migration reference only.
- [`../sql/na_schema.sql`](../sql/na_schema.sql) — number-analysis DB schema.
- [`../sql/na_sample.sql`](../sql/na_sample.sql) — populated sample DB matching the legacy XML fixture.
- [`../tools/na_convert.py`](../tools/na_convert.py) — XML-to-DB migration tool.
