# mod_mmtel — Configuration from the Database

How mod_mmtel gets its settings out of a database, how to change them, and
what the module does with them. Written for someone who knows basic SQL but
has never touched FreeSWITCH or this module.

This guide covers the **module configuration** tables (`cfg_*`). The routing
tables (`na_*`, number analysis) work the same way but are a separate system —
see [NUMBER_ANALYSIS.md](NUMBER_ANALYSIS.md). Per-parameter meanings and
defaults are in [CONFIGURATION.md](CONFIGURATION.md) §2; this guide explains
the *mechanism* and does not repeat that list.

**How the examples were checked.** Every SQL statement here was run against a
real SQLite database built from [`sql/cfg_schema.sql`](../sql/cfg_schema.sql).
The module behaviour (log lines, what happens on failure) is taken from
reading the C source, not from a live FreeSWITCH run — no node was reachable
when this was written. Source references are given so you can check.

## Contents

1. [The big picture](#1-the-big-picture)
2. [Tutorial: your first database-driven setting](#2-tutorial-your-first-database-driven-setting)
3. [How the tables model the configuration](#3-how-the-tables-model-the-configuration)
4. [How loading works inside the module](#4-how-loading-works-inside-the-module)
5. [How-to recipes](#5-how-to-recipes)
6. [Reference](#6-reference)
7. [Gotchas and troubleshooting](#7-gotchas-and-troubleshooting)

---

## 1. The big picture

Older versions of mod_mmtel read everything from one XML file, `mmtel.conf`.
Now that file is only a **bootstrap stub**. It holds the things the module
needs *before* it can read a database:

| Stays in `mmtel.conf` | Why |
|---|---|
| `redis-*` settings, optional `<ha>` | Redis is started first; it is also the safety net if the database is down. |
| `<config><db dsn="…"/>` | The address of the configuration database. The module cannot read the database to find out where the database is. |
| `<number-analysis><db dsn="…"/>` | The address of the routing database. |

**Everything else** — gateway names, timers, emergency numbers, roaming rules,
STIR, lawful intercept, the external policy hook — lives in database tables.

```
  provisioning (portal, or you with sqlite3 / psql)
        │  INSERT / UPDATE / DELETE rows
        │  and bump cfg_config.revision      ◄── same transaction
        ▼
  ┌──────────────────────┐
  │  configuration DB    │   cfg_config  cfg_section  cfg_param  cfg_* lists
  └──────────┬───────────┘
             │ sync thread polls cfg_config.revision (every 30 s by default)
             │ …or is woken early by a Redis message / `mmtel cfg-sync`
             ▼
  revision changed?  ── no ──► do nothing
        │ yes
        ▼
  read ALL rows ─► validate ─► build a new "generation" ─► swap pointer
        │ any error                                          (old one is freed
        ▼                                                     when its last
  keep the OLD generation serving; log the error              call finishes)
```

Three ideas carry the whole design:

1. **The revision number is the doorbell.** Nodes do not watch your tables.
   They watch one number, `cfg_config.revision`. Change rows without raising
   it and no node notices (§7, gotcha 1).
2. **Build, then swap.** A reload never edits the running configuration. It
   builds a complete new one on the side and replaces a single pointer only if
   everything validated. A bad edit cannot half-apply.
3. **Fail closed.** If the new configuration is bad, the old one keeps
   serving calls and the module logs why.

---

## 2. Tutorial: your first database-driven setting

Goal: create a configuration database with one setting, point a node at it,
then change the setting while the module is running. You need a FreeSWITCH
box with mod_mmtel installed (see [INSTALLATION.md](INSTALLATION.md)) and
`sqlite3`. About ten minutes.

### Step 1 — create the database and load the schema

```bash
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_schema.sql
```

This creates empty tables. Nothing is configured yet.

### Step 2 — insert the minimum configuration

Only one parameter is mandatory: `scscf-gateway`, the name of the Sofia
gateway that leads back to your S-CSCF. Without it every load fails
(`missing required param scscf-gateway`).

```sql
INSERT INTO cfg_config (id, revision) VALUES (1, 1);          -- the doorbell
INSERT INTO cfg_section (section, enabled) VALUES ('settings', 1);
INSERT INTO cfg_param (section, name, value)
VALUES ('settings', 'scscf-gateway', 'scscf');
```

Run it with:

```bash
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db
```

then paste the statements. Three things to notice:

- `cfg_config` always has exactly one row, `id = 1`. Create it once.
- `cfg_param` is a plain `(section, name, value)` list. Every scalar setting
  is one row.
- Every other setting is optional and falls back to a built-in default (for
  example `max-diversions` defaults to `5`).

### Step 3 — point `mmtel.conf` at the database

In `autoload_configs/mmtel.conf.xml` the stub must contain a `<config>` block
(the full commented stub is [samples/mmtel.conf.xml](samples/mmtel.conf.xml)):

```xml
<config>
  <db dsn="sqlite:///var/lib/freeswitch/db/mmtel_cfg.db"
      poll-interval="30" debounce-ms="1000" channel="mmtel:invalidate"/>
</config>
```

The DSN is `sqlite:///` followed by an **absolute** path (three slashes, then
the leading `/` of the path), or `odbc://dsn:user:pass` for PostgreSQL/MySQL.
The FreeSWITCH user must be able to read and write the file.

### Step 4 — start the module and check

```bash
fs_cli -x "load mod_mmtel"
fs_cli -x "mmtel status"
```

Look for these lines in the output:

```
config: source=db scscf-gateway=scscf profile-cache-ttl=300 max-diversions=5 ...
config: revision=1 dsn=sqlite:///var/lib/freeswitch/db/mmtel_cfg.db
```

`source=db` means the settings came from the database; `revision=1` is the
number this node loaded. The unset parameters show their defaults
(`max-diversions=5`).

If the module fails to load, `fs_cli` or the FreeSWITCH log shows
`mmtel: config load failed: <reason>` — §7 maps each reason to a fix.

### Step 5 — change a setting while it runs

Raise the call-diversion limit. **Change the row and bump the revision in the
same transaction:**

```sql
BEGIN;
INSERT INTO cfg_param (section, name, value)
VALUES ('settings', 'max-diversions', '10');
UPDATE cfg_config SET revision = revision + 1 WHERE id = 1;
COMMIT;
```

(If the row already existed you would `UPDATE` it instead; inserting a
duplicate `(section, name)` fails because that pair is the primary key.)

### Step 6 — make the node pick it up

Either wait up to `poll-interval` (30 s by default), or ask for an immediate
check:

```bash
fs_cli -x "mmtel cfg-sync"      # +OK synced
fs_cli -x "mmtel status"        # max-diversions=10, config: revision=2
```

The log shows `mmtel: configuration reloaded, revision 1 -> 2`.

You have now done the whole cycle. The rest of this document explains each
part in depth.

---

## 3. How the tables model the configuration

The schema mirrors the old XML tree using just **two shapes**.

### 3.1 Scalars → `cfg_param`

Every `<param name= value=/>` or XML attribute became one row:

```
cfg_param (section, name, value)       PRIMARY KEY (section, name)
```

- `section` groups related settings: `settings`, `media`, `conference`,
  `registration`, `identity`, `emergency`, `priority`, `roaming`,
  `lawful-intercept`, `stir`, `im-ssf`, `ics`, `hook`.
- Lookups are **case-insensitive** on both `section` and `name`.
- A nested XML attribute is **flattened with a dot**. XML
  `<stir><as enabled="true"/></stir>` becomes the row
  `('stir', 'as.enabled', 'true')`. Other examples: `lnp.enabled`,
  `enum.trigger-prefix`, `resolve.mode`, `ringback.tone`. The full map is in
  CONFIGURATION.md §2.
- Everything is stored as text. The module converts on read:
  - **int** — `atoi`: `'abc'` silently becomes `0`.
  - **bool** — FreeSWITCH `switch_true`: `true`, `yes`, `on`, `1` and a few
    similar words are true; anything else is false.
  - **string** — copied as is.
- **A missing row means "use the default"**, and the default is written next
  to the read in the code ([`load_settings`](../src/mm_config.c) and friends).

### 3.2 Section switches → `cfg_section`

```
cfg_section (section, enabled)         PRIMARY KEY (section)
```

This replaces "does the XML element exist?". A row with `enabled = 0` and a
missing row mean the same thing: **off**. The distinction matters because
"all defaults" is a legitimate configuration — a section with no `cfg_param`
rows can still be on.

**Not every section looks at this switch.** Reading
[`mm_config.c`](../src/mm_config.c) shows which do:

| Section | Switch is checked? | What "off" does |
|---|---|---|
| `emergency`, `priority`, `roaming`, `lawful-intercept`, `im-ssf`, `ics` | yes | The feature's `configured` flag is false; the feature is inert. |
| `stir` | yes | Loads only `mode` and `cert-cache-ttl`, then stops. Signing, verification and spam handling are not read. |
| `hook` | yes | The external policy hook is inert and no `cfg_hook` rows are read. |
| `settings`, `media`, `conference`, `registration`, `identity` | **no** | Their `cfg_param` rows are always read; a missing or `0` switch does not disable them. |

CONFIGURATION.md §2 says a section is present only if its switch is `1`,
for all sections. For the last row of this table that is not what the code
does. Set the switch to `1` for every section you use anyway — it is
harmless and matches what the portal expects.

### 3.3 Repeating items → one table each

Anything that was a repeated XML child element gets its own table:

| Table | XML it replaces | Columns the loader reads | Cap |
|---|---|---|---|
| `cfg_emergency_number` | `<emergency><number>` | `seq, number` | 16 |
| `cfg_priority_namespace` | `<priority><namespace>` | `seq, name` | 8 |
| `cfg_roaming_visited` | `<roaming><visited>` | `seq, match_expr, policy, route, anchor` | 32 |
| `cfg_li_endpoint` | `<lawful-intercept><endpoint>` | `seq, name, x2, x3` | 8 |
| `cfg_announcement` | `<media><announcements><announce>` | `seq, id, file` | 8 |
| `cfg_wildcard` | `<identity><wildcards><wildcard>` | `seq, match_expr, impu` | 32 |
| `cfg_lnp_map` | `<identity>…<lnp><map>` | `seq, e164, rn` | 64 |
| `cfg_enum_map` | `<identity>…<enum><map>` | `seq, e164, uri` | 64 |
| `cfg_stir_cert` | `<stir><vs><cert>` | `seq, x5u, file` | 8 |
| `cfg_imssf_trigger` | `<im-ssf><trigger dp=>` | `dp` (primary key) | bounded by the key |
| `cfg_hook` | *(none — database-native)* | all columns | 5 points |

**`seq` is the order, and the order can be the policy.** A SQL table has no
inherent row order. Two tables are *first match wins* — `cfg_roaming_visited`
and `cfg_wildcard` — so row order decides which rule applies. The loader
always reads with `ORDER BY seq`, so reloads over the same data behave
identically. `seq` is **not** unique: nothing stops two rows sharing a value,
and then the order between them is undefined. Give each row its own number.

**Caps are hard errors.** Each table fills a fixed-size C array. If a table
has more rows than its cap, the whole reload is rejected with e.g.
`cfg_roaming_visited: 33 rows exceeds cap of 32` and the old configuration
keeps serving. (The old XML loader silently dropped the extras.)

### 3.4 The revision doorbell → `cfg_config`

```
cfg_config (id, revision)              single row, id = 1
```

`revision` is a counter. Nodes compare it with the revision of the generation
they are running. **Only a higher number triggers a reload.**

---

## 4. How loading works inside the module

This section follows the code. File names are in `src/`.

### 4.1 Startup

`mod_mmtel.c` does, in order:

1. Reads the Redis parameters from `mmtel.conf` and starts the Redis client.
2. Calls `mm_config_load_and_swap(startup=1)` ([`mm_config.c`](../src/mm_config.c)):
   1. Opens `mmtel.conf` and runs `parse_bootstrap()` to get the DSNs,
      `poll-interval`, `debounce-ms` and `channel`. A missing `<config><db dsn>`
      is an error: `<config> needs a <db dsn="..."/> element`.
   2. Calls `mm_cfg_db_load()` ([`mm_cfg_db.c`](../src/mm_cfg_db.c)) to read the
      database into a flat snapshot (§4.2).
   3. If the database cannot be read **at startup only**, falls back to the
      Redis copy of the last good configuration (§4.5).
   4. Calls `build_from_rows()`, which interprets the snapshot (§4.3).
   5. Builds the number-analysis index from its own database (see warning in
      §4.4).
   6. Swaps the new generation in under a mutex.
3. If step 2 fails, logs `mmtel: config load failed: <reason>` and the module
   **refuses to load** (`SWITCH_STATUS_GENERR`).
4. Starts the sync thread (§4.4).

### 4.2 Reading the database (`mm_cfg_db_load`)

The loader makes **no assumptions about meaning** — it just copies rows into
memory. In order it:

1. Reads `SELECT revision FROM cfg_config WHERE id = 1`.
2. Reads all of `cfg_param`, then all of `cfg_section`.
3. For each of the eleven list tables: `COUNT(*)` to size an array, then
   `SELECT … ORDER BY seq` to fill it.

Because it counts first and allocates exactly, there is no growth logic.
Field sizes are fixed, and **over-long values are silently truncated** — see
§6.3.

The reads are separate statements, not one transaction. That is why you
should still change data and revision in one transaction (§7, gotcha 6).

### 4.3 Interpreting the rows (`build_from_rows`)

A set of `load_*` functions turns the snapshot into typed structures, each
reading its own section: `load_settings`, `load_identity`, `load_emergency`
(emergency **and** priority), `load_roaming`, `load_lawful`, `load_stir`,
`load_imssf`, `load_ics`, `load_hook`. This is where validation happens:

| Check | Error text |
|---|---|
| `scscf-gateway` present and non-empty | `missing required param scscf-gateway` |
| a list table within its cap | `<table>: N rows exceeds cap of M` |
| wildcard `match_expr` compiles as a regex | `bad regex '<pattern>': <reason>` |
| hook point name known | `cfg_hook: unknown point '<x>'` |
| hook `fail_policy=closed` not on `ON_RESPONSE` / `POST_DIAL` | `cfg_hook <point>: fail_policy=closed is not supported at this hook point …` |
| hook `timeout_ms >= connect_timeout_ms` | `cfg_hook <point>: timeout_ms (a) < connect_timeout_ms (b)` |
| enabled hook has a URL | `cfg_hook <point>: enabled with empty url` |
| hook's packed columns fit | `cfg_hook <point>: packed config too long … shorten header_allowlist` |

Anything not in this table is **not validated**. In particular, an unknown
`cfg_param` name is ignored without a word, so a typo such as `max-diversion`
leaves the default in force (§7, gotcha 3).

### 4.4 Staying current: the sync thread

[`mm_sync.c`](../src/mm_sync.c) runs one thread that repeats a *cycle*:

1. Sleep until the next poll, or until woken.
2. **Config phase.** Read `cfg_config.revision` (one cheap query). If
   `db_revision <= running_revision`, stop: nothing to do. Otherwise call
   `mm_config_load_and_swap(startup=0)` and log
   `mmtel: configuration reloaded, revision A -> B`.
3. **Number-analysis phase.** The same idea for `na_config.revision`.

What wakes the thread early:

| Trigger | Latency |
|---|---|
| Normal poll | up to `poll-interval` (default 30 s). Setting it to `0` disables polling and is only sensible in a test rig. |
| A message on the Redis channel (`mmtel:invalidate` by default) | about `debounce-ms` (default 1 s). The message **content is ignored** — any message is just a nudge. |
| `mmtel cfg-sync` | immediate; runs one cycle now. |
| `mmtel reload` | immediate; **forces** a rebuild even if the revision did not move. |

The debounce window is *leading-edge*: the first nudge starts a timer, and
later nudges inside it do not push it back, so a stream of nudges cannot
starve the rebuild.

The portal does not publish to Redis; it sends `mmtel cfg-sync` (or
`mmtel reload` for "force") over ESL. If you provision by hand, the 30-second
poll is your safety net, and publishing to the channel is an optional
speed-up.

> **Warning — a config reload also rebuilds number analysis.** Step 5 of
> startup (`build_analysis`) runs inside every `mm_config_load_and_swap`. If
> the number-analysis database is unreachable or its data is bad, a
> configuration reload **fails**, even if your `cfg_*` change was fine. The
> error text will be about the `na_*` side. Check both databases when a
> reload fails unexpectedly.

### 4.5 The Redis last-good copy

After each **successful database load that went live**, the module stores the
whole row snapshot in Redis at `<redis-key-prefix>:config:rows` (no expiry,
up to 256 KiB; if bigger it logs a warning and skips the copy).

It is used in exactly one situation: **startup, when the database cannot be
opened or read**. The module then loads the cached snapshot, logs a warning

```
mmtel: config database unavailable (<reason>), loaded last good config from the redis cache
```

and `mmtel status` shows `config: source=redis`. Because the loaded revision
is the cached one, the sync thread keeps polling and switches to the database
(`source=db`) as soon as it is back and has a higher revision.

It is **not** used on a reload: a running node already holds a good
generation, so a failed reload just keeps it. If neither the database nor the
cache is available at startup, the module does not load.

### 4.6 Swapping safely

Each loaded configuration is a **generation** with its own memory pool and a
reference count. A call that starts acquires the current generation and
releases it when finished. A reload builds a new generation, then, under a
mutex, replaces the "current" pointer and drops the old one. The old
generation's memory is freed only when its last in-flight call lets go, so a
call never sees its settings change midway.

A generation that fails to build is destroyed and never becomes current; the
failure leaves no trace except the log line.

### 4.7 What needs a restart

Everything read from the database is hot, **except**:

- the `redis-*` settings and `<ha>` in `mmtel.conf` (Redis is bound at module
  load);
- four hook scalars: `breaker_threshold`, `breaker_cooldown_secs`,
  `pool-size`, `worker-threads` (CONFIGURATION.md §2.15);
- the Redis **channel** name: the subscription is made once, when the sync
  thread starts. (Poll interval and debounce *are* re-read from each new
  generation.)

---

## 5. How-to recipes

All are SQL, all inside a transaction, all end by bumping the revision.
Afterwards, `fs_cli -x "mmtel cfg-sync"` on each node, or wait for the poll.

### 5.1 Turn a section on

`roaming` as an example. If the row exists:

```sql
BEGIN;
UPDATE cfg_section SET enabled = 1 WHERE section = 'roaming';
UPDATE cfg_config  SET revision = revision + 1 WHERE id = 1;
COMMIT;
```

If it does not exist yet, insert instead of update:

```sql
BEGIN;
INSERT INTO cfg_section (section, enabled) VALUES ('roaming', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('roaming', 'mode', 'local'),
  ('roaming', 'home-network-id', 'ims.homeplmn.example'),
  ('roaming', 'default-policy', 'home');
UPDATE cfg_config SET revision = revision + 1 WHERE id = 1;
COMMIT;
```

### 5.2 Add an emergency number

Append at the end of the order:

```sql
BEGIN;
INSERT INTO cfg_emergency_number (seq, number)
SELECT COALESCE(MAX(seq), 0) + 1, '100' FROM cfg_emergency_number;
UPDATE cfg_config SET revision = revision + 1 WHERE id = 1;
COMMIT;
```

The cap is 16 rows; the 17th makes the reload fail.

### 5.3 Reorder first-match-wins rules

Swap the first two roaming rules by swapping their `seq`:

```sql
BEGIN;
UPDATE cfg_roaming_visited
   SET seq = CASE seq WHEN 1 THEN 2 WHEN 2 THEN 1 END
 WHERE seq IN (1, 2);
UPDATE cfg_config SET revision = revision + 1 WHERE id = 1;
COMMIT;
```

### 5.4 Change one setting

```sql
BEGIN;
UPDATE cfg_param SET value = '30'
 WHERE section = 'settings' AND name = 'no-reply-timer';
UPDATE cfg_config SET revision = revision + 1 WHERE id = 1;
COMMIT;
```

`UPDATE` changes nothing (and raises no error) if the row does not exist.
Check with `SELECT` first, or `INSERT` for a setting you never set.

### 5.5 Migrate an old XML `mmtel.conf`

```bash
python3 tools/cfg_convert.py docs/samples/mmtel-legacy-full.xml > cfg.sql 2> mmtel.conf.new
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_schema.sql
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < cfg.sql
```

SQL goes to stdout and a reduced bootstrap `mmtel.conf` to stderr. An
unrecognised top-level element aborts with no output rather than dropping it.
Element order becomes `seq`, so first-match lists keep their order.

### 5.6 Start from the sample

[`sql/cfg_sample.sql`](../sql/cfg_sample.sql) is a complete populated example
(54 `cfg_param` rows, every list table):

```bash
sqlite3 mmtel_cfg.db < sql/cfg_schema.sql
sqlite3 mmtel_cfg.db < sql/cfg_sample.sql
```

### 5.7 Roll back a bad change

A node never sees a *lower* revision as a change, so do **not** restore an
old backup and leave the revision low. Either:

- undo your edits in a new transaction and bump the revision **up** as usual; or
- restore data, set the revision above anything a node has seen, then run
  `fs_cli -x "mmtel reload"` on each node (this forces a rebuild regardless).

If a bad change was rejected by validation, you need no rollback on the node:
it is still running the previous generation. Fix the data and bump again.

### 5.8 Give different nodes different settings

All nodes sharing a DSN get identical `cfg_param` values, including
`node-id`, which **must be unique per node**. Use one configuration database
per node (or per group) and set each node's `<config><db dsn>` accordingly.
Redis settings are already per-node because they live in each `mmtel.conf`.

### 5.9 Check what a node is running

```bash
fs_cli -x "mmtel status"
```

Relevant lines: `config: source=…`, `config: revision=… dsn=…`, and the
`sync:` line:

```
sync: thread=running subscriber=up last-sync-age=12s cycles=40 rebuilds=2 failures=0 fail-run=0 last-error=(none)
```

`last-sync-age` is how far this node may be behind the database — the number
worth alerting on. `fail-run` counts consecutive failed cycles.

---

## 6. Reference

### 6.1 `mmtel.conf` `<config><db>` attributes

| Attribute | Default | Meaning |
|---|---|---|
| `dsn` | *(required)* | `sqlite:///absolute/path` or `odbc://dsn:user:pass`. |
| `poll-interval` | `30` | Seconds between revision polls. `0` disables polling. Negative values reset to 30. |
| `debounce-ms` | `1000` | Window for coalescing Redis nudges. Negative values reset to 1000. |
| `channel` | `mmtel:invalidate` | Redis channel that wakes the sync thread. |

The sync thread sleeps for the **shorter** of the config and
number-analysis `poll-interval`, and uses the shorter `debounce-ms`.

### 6.2 `mmtel` commands that touch configuration

| Command | Effect |
|---|---|
| `mmtel status` | Source, revision, DSN, sync statistics, and the values of the main settings. |
| `mmtel cfg-sync` | Run one sync cycle now. Reloads only if the revision is higher. Prints `+OK synced` or `-ERR sync failed (…), kept previous config`. |
| `mmtel reload` | Rebuild unconditionally. Prints `+OK reloaded` or `-ERR reload failed (…), kept previous config`. |
| `mmtel na-sync` | Same as `cfg-sync` in this build — both run the whole cycle (config and number analysis). |

### 6.3 Size limits

Values are copied into fixed buffers and **truncated without error**:

| Field | Usable length |
|---|---|
| `cfg_section.section`, `cfg_param.section` | 31 characters |
| `cfg_param.name` | 63 characters |
| `cfg_param.value`, and every list-table column | 255 characters |
| Redis last-good copy | 256 KiB total |

The schema allows `VARCHAR(256)`, which is one more character than is
actually kept.

### 6.4 Parameters the loader reads

Section → names. Meanings and defaults: CONFIGURATION.md §2 (see the last
paragraph below for names that file does not list).

- **settings**: `scscf-gateway` (required), `cs-gateway`, `profile-cache-ttl`,
  `max-diversions`, `no-reply-timer`, `ccbs-recall-window`, `on-hss-failure`,
  `on-ocs-failure`, `default-domain`, `stn-sr`, `reverse-stn`, `e-stn-sr`,
  `eatf`, `node-id`, `anchor-media-mode`
- **conference**: `factory-uri-match`, `room-prefix`
- **media**: `mode`, `mrfp-gateway`, `prbt-media-dir`, `hook-media-dir`, `ringback.tone`
- **registration**: `reg-default-expires`, `dialog-count-ttl`
- **identity**: `resolve.mode`, `resolve.external-gateway`, `lnp.enabled`,
  `lnp.trigger-categories`, `lnp.trigger-prefix`, `lnp.orig-enabled`,
  `lnp.orig-trigger-categories`, `lnp.orig-trigger-prefix`,
  `lnp.orig-splice-ruri`, `enum.enabled`, `enum.trigger-categories`,
  `enum.trigger-prefix`
- **emergency**: `service-urn-prefix`, `upstream-marker-var`, `charge`
- **priority**: `bypass-barring`, `bypass-charging-deny`
- **roaming**: `mode`, `home-network-id`, `default-policy`
- **lawful-intercept**: `mode`, `iri-sink`, `cc-sink`
- **stir**: `mode`, `cert-cache-ttl`, `as.enabled`, `as.attest`,
  `as.signing-key`, `as.x5u`, `vs.enabled`, `vs.iat-freshness`,
  `vs.trust-store`, `spam.threshold`, `spam.action`, `spam.target`,
  `spam.announce-id`
- **im-ssf**: `enabled`, `require-subscription`
- **ics**: `msc-server-trunk`
- **hook**: `pool-size`, `worker-threads`, `queue-depth`, `media-sink-dir`

CONFIGURATION.md's `settings` table does not list `cs-gateway` or
`ccbs-recall-window`, but the loader reads both. STIR's spam handling is on
only when `spam.action` has a row — it has no separate on/off.

### 6.5 `cfg_hook` columns

One row per interception point (`ON_INVITE`, `PRE_ROUTING`, `PRE_ANSWER`,
`ON_RESPONSE`, `POST_DIAL`). Defaults are in the schema. Because every list
table is read into four 255-character columns, the loader packs the numeric
columns of `cfg_hook` into one string
(`vendor:enabled:timeout_ms:…:header_allowlist`). Consequences: a very long
`header_allowlist` is rejected (error above), and **no packed column
(`vendor`, `fail_policy`, `header_allowlist`, …) may contain `:`** — the
string is split on colons, so a colon would cut the value short.

### 6.6 Database portability

The schema file claims portability across SQLite, PostgreSQL and MySQL. The
generic loading code is portable, but the `cfg_hook` query in `mm_cfg_db.c`
uses `rowid` and the `||` concatenation operator. `rowid` exists only in
SQLite, and `||` means "or" in MySQL by default. As written, a `cfg_hook`
table **with rows** is only known to work on SQLite; with other databases the
load of that table, and therefore the whole generation, would fail. An empty
`cfg_hook` is fine. This was read from the code, not tested on those
databases.

### 6.7 Error messages

| Message | Meaning |
|---|---|
| `cannot open mmtel.conf` | The stub file is missing or unparsable. |
| `<config> needs a <db dsn="..."/> element` | The stub has no `<config>` block, or no `dsn`. |
| `<number-analysis> needs a <db dsn="..."/> element` | A `<number-analysis>` block exists without a DSN. |
| `cannot open config dsn '<dsn>'` | Bad DSN, wrong path, or no permission. |
| `cfg_config read failed: …` | The schema is not loaded (table missing), or the database errored. |
| `cfg_param select failed: …` (and similar) | Query failure on that table. |
| `missing required param scscf-gateway` | No `('settings','scscf-gateway',…)` row, or it is empty. |
| `<table>: N rows exceeds cap of M` | Too many rows in a list table (§3.3). |
| `bad regex '…': …` | A `cfg_wildcard.match_expr` is not valid PCRE. |
| `cfg_hook …` | See §4.3. |
| `… and no redis cache` | Startup: database failed and Redis has no last-good copy. |
| `mmtel: sync failed (N in a row): …` | Sync thread. Logged at DEBUG, escalating to WARNING from the third consecutive failure. |

At startup, any of these makes the module refuse to load. After startup, any
of these leaves the previous configuration serving.

---

## 7. Gotchas and troubleshooting

1. **I changed a row and nothing happened.** You did not raise
   `cfg_config.revision`. Nodes only look at the revision. The portal does this
   for you (every `Cfg*` model carries the bump); hand-written SQL must do it.
2. **I raised the revision but a node did not change.** Check
   `mmtel status` for `last-error=`. Most often the reload was rejected and the
   node is correctly still on the old generation — fix the error and bump
   again. Remember the number-analysis rebuild can be the cause (§4.4 warning).
3. **My setting has no effect, and there is no error.** Names are not
   validated. Compare the spelling with §6.4, check you wrote
   `max-diversions` and not `max-diversion`, and that `section` is correct.
   A bad number becomes `0` silently.
4. **A rule that should win does not.** Rows are ordered by `seq`. Check for
   duplicate `seq` values and confirm the order with
   `SELECT * FROM cfg_roaming_visited ORDER BY seq;`.
5. **The reload fails with a cap error.** You have more rows than the table's
   cap (§3.3). The array sizes are compile-time constants; remove rows or
   rebuild the module with a larger constant.
6. **Edit data and revision in one transaction.** The loader reads the tables
   with separate statements. If you commit data first and the revision later,
   a node may load half your change. If data and revision are committed
   together, a read that straddles the commit is corrected by the next poll
   (the revision it stored is lower than the database's, so it reloads).
7. **Lowering the revision does nothing.** A reload needs
   `db_revision > running_revision`. After a restore, use `mmtel reload`.
8. **Values look cut off.** Anything over 255 characters is truncated
   silently (§6.3). Shorten it or put long paths in a file the module reads.
9. **Module will not load after an upgrade or move.** Read the
   `mmtel: config load failed:` line, then use §6.7. If it says
   `cfg_config read failed`, the schema was never loaded into the database
   that DSN points at (check the path in the DSN).
10. **Node started on `source=redis`.** The database was unreachable at
    boot. The node runs the last good configuration and moves to the database
    on its own once it is reachable and its revision is higher; fix the
    database, then check `mmtel status`.
11. **The doc-set is partly out of date.** CONFIGURATION.md §4 ("Reload &
    validation checklist") still describes the XML era (edit `mmtel.conf`,
    `reloadxml`, `reload mod_mmtel`). For database settings the correct steps
    are in §2 and §5 of this guide.
12. **Before relying on this in production.** The module-side behaviour
    described here is from the source. Run through §2 once on a real node and
    confirm the log lines and `mmtel status` output match.

---

*Source files described: [`mm_config.c`](../src/mm_config.c),
[`mm_cfg_db.c`](../src/mm_cfg_db.c), [`mm_sync.c`](../src/mm_sync.c),
[`mod_mmtel.c`](../src/mod_mmtel.c), [`sql/cfg_schema.sql`](../sql/cfg_schema.sql),
[`sql/cfg_sample.sql`](../sql/cfg_sample.sql).*
