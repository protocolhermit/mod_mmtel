# mod_mmtel Number Analysis — Complete Guide

From first configuration to internals. This guide covers how `mod_mmtel` decides what
to do with a phone number, how to configure that decision in the database, how the
data is stored and indexed, and how to make a change take effect on a running node.

| If you are… | Read |
|---|---|
| New to the module, want something working | [Part 1 — Concepts](#part-1--concepts-in-five-minutes) then [Part 2 — Tutorial](#part-2--tutorial-your-first-number-analysis) |
| An operator with a specific job to do | [Part 3 — How-to guides](#part-3--how-to-guides) |
| Looking up a column, limit, command or error | [Part 4 — Reference](#part-4--reference) |
| Debugging a misroute, or changing the code | [Part 5 — How it works internally](#part-5--how-it-works-internally) |
| Hitting something odd | [Part 6 — Gotchas](#part-6--gotchas-and-things-that-surprise-people) |

**Provenance.** Everything here was derived from the source in `src/mm_analysis.c`,
`mm_na_index.c`, `mm_na_match.c`, `mm_na_db.c`, `mm_na_scope.c`, `mm_sync.c`,
`mod_mmtel.c`, the SQL in `sql/`, and the portal in `mmtel_portal/`. The `analyze`
outputs shown in the tutorial were **traced by hand from the code against the sample
data in `sql/na_init.sql`**, not captured from a live node — run the same commands on
your node and compare. Where the older docs (`CONFIGURATION.md`, `FEATURES.md`) disagree
with the code, this guide follows the code and says so in [Part 6](#part-6--gotchas-and-things-that-surprise-people).

---

## Part 1 — Concepts in five minutes

### 1.1 What number analysis does

Every call that enters `mod_mmtel` carries two numbers: the **calling** party and the
**called** party. Before any supplementary service (barring, diversion, charging…) can
run, the module needs answers to questions such as:

* Is the called number one of *our* local numbers, or national, or international?
* What is the number in canonical form (`+9111…`), regardless of how it was dialled
  (`0 98…`, `00 44…`, `+44…`)?
* Which operator-defined group does it belong to, and what extra data hangs off it
  (billing zone, operator, tags)?

Number analysis answers those, in the database, with no code changes.

### 1.2 The vocabulary

| Term | Meaning |
|---|---|
| **Subject** | The digit string being analysed. Normally the dialled digits; if the URI carries `;rn=` (a ported number's routing number) the **rn** is the subject instead. |
| **Call-source** | A label for *where the subscriber lives*, e.g. `csDelhi`. Comes from the subscriber's HSS profile (`<call-source>` element). |
| **PANI** | The `P-Access-Network-Info` SIP header, e.g. the radio cell the subscriber is camped on. |
| **Token** | A short string extracted from PANI (e.g. the first 5 digits of a cell id). |
| **Location** | A label produced from *(call-source, token)*, e.g. `delhi-lte`. |
| **DN-set** | A named collection of numbers ("Directory Numbers") — exact numbers, prefixes, ranges and regexes. Being *in* a DN-set is what "member" means. |
| **DN entry** | One line in a DN-set: "any number starting `+91114044`". |
| **Plan** (numbering plan) | An ordered list of regex **rules** that normalise the number and stamp a **category** on it. |
| **Plan rule** | One regex, optionally with a replacement template and a category. |
| **Fallback plan** | If a plan has no matching rule, the next plan to try. |
| **Category** | A free-text label (`local`, `national`, `international`, `helpline`…) used later by barring and routing. |
| **Metadata (attrs)** | Key/value pairs attached to a DN entry, exported as channel variables. |
| **Revision** | A counter that tells each node "the database has changed". |
| **Snapshot / index** | The in-memory structure built from the database. Calls only ever read it; the database is never queried on the call path. |

### 1.3 The pipeline

```mermaid
flowchart TD
    A["Input string<br/>sip:+911140445250@ims.example;rn=…<br/>or tel:, or bare digits"] --> B["1 Pre-parse<br/>strip scheme, @host, params<br/>keep digits and a leading +<br/>read rn= and npdi"]
    B --> C["Subject = rn if present,<br/>else dialled digits"]
    C --> D["2 Resolve location<br/>PANI rules → token<br/>location rules (call-source, token) → location"]
    D --> E["3 Pick DN-set<br/>na_location_map[location]<br/>else the default DN-set"]
    E --> F["4 DN-set lookup<br/>exact → prefix → range → regex<br/>best by priority, then length, then id"]
    F --> G{"Member?"}
    G -- yes --> H["Optional per-entry rewrite<br/>entry category / tags / attrs recorded<br/>plan = the DN-set's plan"]
    G -- no --> I["plan = global plan"]
    H --> J["5 Plan rules<br/>first matching rule wins<br/>rewrite number, set category"]
    I --> J
    J --> K{"Matched?"}
    K -- no --> L["follow fallback plan<br/>(max 4 plans in the chain)"]
    L --> J
    K -- yes --> M["Result: number, category,<br/>location, dn_set, member,<br/>tags, attrs"]
    L -- "chain ends" --> M
```

The module runs this pipeline **twice per call** — once for the caller (direction
*calling*) and once for the callee (direction *called*) — using the same location for
both.

### 1.4 Where the data lives

All configuration is in **database tables prefixed `na_`**. The module is told only
*which database* through a tiny bootstrap block in `mmtel.conf.xml`. Nothing about
numbers is in XML any more.

```mermaid
flowchart LR
    X["mmtel.conf.xml<br/>&lt;number-analysis&gt;&lt;db dsn=…/&gt;"] -->|"only the DSN + poll settings"| M
    DB[("na_* tables<br/>SQLite / PostgreSQL / MySQL")] -->|"loaded off the call path"| M["mod_mmtel<br/>in-memory snapshot"]
    P["mmtel_portal (web UI)"] -->|"edits rows"| DB
    S["SQL scripts / your tooling"] -->|"edits rows"| DB
    M -->|"per call, read-only"| C["call processing<br/>channel variables"]
```

---

## Part 2 — Tutorial: your first number analysis

**Goal:** by the end you will have a database with demo data, a node reading it, and
you will have changed a rule and watched the analysis result change.

**You need:** a node with `mod_mmtel` loaded and `fs_cli`, plus `sqlite3`. (PostgreSQL
and MySQL work too — see [§3.12](#312-use-postgresql-or-mysql-instead-of-sqlite).)

### Step 1 — Create the database with demo data

```bash
sudo mkdir -p /var/lib/mmtel
sudo sqlite3 /var/lib/mmtel/na.db < sql/na_init.sql
```

`sql/na_init.sql` is idempotent: it creates every table with `CREATE TABLE IF NOT EXISTS`
and inserts demo rows with `INSERT OR IGNORE`. Running it twice is safe and never drops
data. Check:

```bash
sqlite3 /var/lib/mmtel/na.db "SELECT id,name FROM na_dn_set; SELECT revision FROM na_config;"
# 1|delhi
# 2|mumbai
# 3|default
# 1
```

> `na_init.sql` uses SQLite's `INSERT OR IGNORE`. For PostgreSQL/MySQL load
> `sql/na_schema.sql` (tables only) and adapt `sql/na_sample.sql` for the data.

The FreeSWITCH user must be able to read the file (and, for SQLite, write the directory,
because SQLite creates journal files next to the database).

### Step 2 — Point the module at it

In `mmtel.conf.xml` (the bootstrap file — see
[`docs/samples/mmtel.conf.xml`](samples/mmtel.conf.xml)) add:

```xml
<number-analysis>
  <db dsn="sqlite:///var/lib/mmtel/na.db"/>
</number-analysis>
```

That is the whole XML configuration. Defaults: poll every 30 s, debounce 1000 ms.

Then reload:

```
fs_cli> mmtel reload
+OK reloaded
```

If it fails you get `-ERR reload failed (<reason>), kept previous config` — the reason
is one of the messages in [§4.9](#49-build-time-validation-errors).

Verify the index is loaded:

```
fs_cli> mmtel status
...
number-analysis revision: 1
dn-set delhi: 3 entries (plan local, built@rev 1)
dn-set mumbai: 1 entries (plan local, built@rev 1)
dn-set default: 1 entries (plan local, built@rev 1)
default dn-set: default
global plan: global-dn
```

### Step 3 — Analyse a number (no call needed)

`mmtel analyze` runs the same engine the call path uses, against the live index.

**A number outside any DN-set, dialled internationally:**

```
fs_cli> mmtel analyze 00442071234567 called
number=00442071234567 digits=00442071234567 lrn= npdi=0 location= dn_set=default member=0 plan=global-dn rule=0 normalized=+442071234567 category=international
  winner: (no DN entry matched)
```

Read it left to right: no call-source and no PANI → empty location → the **default**
DN-set (`default`, which only knows `+9111…`) → not a member → the **global plan**
(`global-dn`) → its first rule `^00(\d+)$` matched (rule index 0), rewrote the number to
`+442071234567` and set category `international`.

**A Delhi number, with the cell that places the subscriber in Delhi:**

```
fs_cli> mmtel analyze +911140445250 called call-source=csDelhi pani=3GPP-E-UTRAN-FDD;utran-cell-id-3gpp=405870123456789 candidates
number=+911140445250 digits=+911140445250 lrn= npdi=0 location=delhi-lte dn_set=delhi member=1 plan=local rule=0 normalized=+911140445250 category=local
  winner: entry_id=3 priority=0 match_type=range tags=(none)
  candidate: source=prefix entry_id=1 priority=0 match_len=9
  candidate: source=range entry_id=3 priority=0 match_len=10  <- WINNER
  ordering: priority DESC, match_len DESC, entry_id ASC
```

What happened:

1. PANI rule `eutran-fdd` matched access-type `3GPP-E-UTRAN-FDD`, read parameter
   `utran-cell-id-3gpp`, captured the first five digits → token `40587`.
2. Location rule `delhi-lte` (`call_source_re ^csDelhi$`, `token_re ^40587$`) matched →
   location `delhi-lte`.
3. `na_location_map` maps `delhi-lte` → DN-set `delhi`.
4. Two entries in `delhi` match: prefix `+91114044` (length 9) and range
   `911140445200–911140445299` (they share the leading digits `9111404452`, length 10).
   Priorities are equal, so the **longer** match wins → the range.
5. A member uses its DN-set's plan, `local`. Rule 0 (`direction=called`,
   `^\+9111\d{8}$`) matched → category `local`.

> The `pani=` argument must not contain spaces on the CLI (arguments are split on
> spaces). A real header has `; ` with a space — the parser tolerates that, so leaving
> it out for the CLI is fine.

**The same number without the PANI** shows why location matters:

```
fs_cli> mmtel analyze +911140445250 called call-source=csDelhi
number=+911140445250 … location=csDelhi dn_set=default member=1 plan=local …
```

With no PANI, the PANI-dependent location rules are skipped and the location falls back
to the call-source itself (`csDelhi`). There is no `na_location_map` row for `csDelhi`,
so the **default** DN-set is used (see [§5.2](#52-stage-by-stage) for why).

### Step 4 — Change something and make it effective

Add a rule that classifies Delhi's emergency number `112` as `emergency` in the global
plan. Rules are evaluated by `priority DESC, seq`, so give it a high priority:

```bash
sqlite3 /var/lib/mmtel/na.db <<'SQL'
BEGIN;
INSERT INTO na_plan_rule (id, plan_id, direction, match_mode, match_expr, category, priority, seq)
VALUES (10, 2, 2, 2, '^112$', 'emergency', 100, 10);
INSERT INTO na_change_log (revision, scope, scope_key, changed_at)
VALUES (2, 'plan', 'global-dn', CURRENT_TIMESTAMP);
UPDATE na_config SET revision = 2, updated_at = CURRENT_TIMESTAMP WHERE id = 1;
COMMIT;
SQL
```

Three things happened in one transaction: the row was added, a change-log row was
written, and the **revision** was bumped. The bump is the signal. Within 30 s (the poll
interval) the node notices; to apply it now:

```
fs_cli> mmtel na-sync
+OK synced
fs_cli> mmtel analyze 112 called
number=112 digits=112 lrn= npdi=0 location= dn_set=default member=0 plan=global-dn rule=0 normalized=112 category=emergency
```

You have now done the full loop: edit → bump revision → sync → verify. The rest of this
guide explains every part of it.

---

## Part 3 — How-to guides

All SQL below is portable across SQLite, PostgreSQL and MySQL unless noted. After every
change, finish with [§3.10 Make a change effective](#310-make-a-change-effective).

> **Primary keys are not auto-generated** by the schema (`id BIGINT NOT NULL PRIMARY
> KEY`). Supply an `id` yourself when inserting by hand. The portal does this for you.

### 3.1 Add a DN-set

A DN-set needs a plan to use for its members.

```sql
INSERT INTO na_dn_set (id, name, plan_id) VALUES (4, 'chennai', 1);
```

Then say *when* it applies — either map a location to it ([§3.7](#37-route-by-location-call-source--access-network)) or make it the default
([§3.9](#39-change-the-default-dn-set-or-the-global-plan)).

Rules of thumb:

* `name` is unique, ≤ 64 characters. It is what appears in `mmtel_dn_set` and in
  `na_change_log.scope_key`.
* `enabled = 0` removes the DN-set **and its entries** from the index. Be careful: any
  `na_location_map` row, or `na_config.default_dn_set_id`, pointing at a disabled set
  makes the whole build fail ([§4.9](#49-build-time-validation-errors)).

### 3.2 Add numbers to a DN-set

Pick the `match_type` that fits. All four live in `na_dn_entry`:

| You want to match | `match_type` | Columns used |
|---|---|---|
| One specific number | 1 exact | `pattern` |
| Everything starting with… | 2 prefix | `pattern` |
| A contiguous block | 3 range | `range_start`, `range_end` |
| Something irregular | 4 regex | `pattern`, `specificity` |

**Exact**

```sql
INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern)
VALUES (20, 1, 1, '+911140449999');
```

**Prefix**

```sql
INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern)
VALUES (21, 1, 2, '+91114044');
```

**Range** (digits only, **no `+`**, inclusive both ends)

```sql
INSERT INTO na_dn_entry (id, dn_set_id, match_type, range_start, range_end)
VALUES (22, 1, 3, '911140445200', '911140445299');
```

**Regex**

```sql
INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern, specificity)
VALUES (23, 1, 4, '^\+91114044[0-4]\d{3}$', 12);
```

`specificity` is only meaningful for regex entries: it stands in for "match length" when
competing against prefixes (see [§5.4](#54-how-the-winner-is-chosen)). Leave it `0` and
the regex loses every tie against a prefix of the same priority.

**What format must the number be in?** The DN lookup uses the **subject exactly as
extracted by the pre-parser**: digits, with a leading `+` kept if it was there, and
nothing else ([§4.2](#42-pre-parsing-the-input)). If your network delivers `+E.164`, write
`+`-prefixed patterns. A pattern `91114044` will **not** match the subject `+911140445250`
for exact/prefix/regex entries (the `+` is a real character in the trie). Ranges are the
exception — they compare numerically and ignore a leading `+` ([§6](#part-6--gotchas-and-things-that-surprise-people)).

### 3.3 Attach data to a number (tags, categories, attributes)

On the DN entry itself:

```sql
UPDATE na_dn_entry
   SET category = 'vip', tags = 'priority,gold'
 WHERE id = 20;

INSERT INTO na_dn_entry_attr (entry_id, akey, avalue) VALUES
  (20, 'operator',     'airtel'),
  (20, 'billing_zone', 'metro');
```

When this entry wins for the **called** party, the call gets channel variables:

| Variable | From |
|---|---|
| `mmtel_dn_tags` | `na_dn_entry.tags`, verbatim |
| `mmtel_dn_entry_id`, `mmtel_dn_priority`, `mmtel_dn_match_type` | the winning entry |
| `mmtel_meta_operator`, `mmtel_meta_billing_zone` | one per `na_dn_entry_attr` row |

* An entry's `category`, if set, becomes the result category **before** the plan runs —
  but a matching plan rule with a category overrides it ([§5.2](#52-stage-by-stage)).
* Attribute keys are sanitised to `[A-Za-z0-9_]` (anything else becomes `_`), so a key
  `a-b` becomes `mmtel_meta_a_b`. A key can never shadow a built-in `mmtel_*` variable.
* **Only the first 8 attributes** are exported (`ORDER BY akey`); extras are dropped with
  a warning in the log. `tags` is truncated at 255 characters.
* `remarks` is for humans and is never injected.

### 3.4 Rewrite a number when it matches a DN entry

Use `rewrite_mode` on the entry:

| `rewrite_mode` | Effect | Requirements |
|---|---|---|
| 0 | none (default) | — |
| 1 | replace the whole number with `rewrite_tpl` literally | `rewrite_tpl` set |
| 2 | regex-substitute using the entry's own regex | `match_type = 4` and `rewrite_tpl` set |

```sql
-- Short code 1800 always becomes a fixed number
INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern, rewrite_mode, rewrite_tpl)
VALUES (30, 1, 1, '1800', 1, '+911140009999');

-- Local 8-digit numbers get +9111 in front
INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern, specificity, rewrite_mode, rewrite_tpl)
VALUES (31, 1, 4, '^([2-9]\d{7})$', 8, 2, '+9111$1');
```

Violating a requirement is caught at build time — the whole index is rejected
([§4.9](#49-build-time-validation-errors)).

The rewritten number then goes through the **plan rules** as their subject.

### 3.5 Normalise and categorise numbers with plan rules

A plan is an ordered rule list. Create one and give it rules:

```sql
INSERT INTO na_plan (id, name, fallback_plan_id) VALUES (3, 'chennai-plan', 2);  -- falls back to global-dn

INSERT INTO na_plan_rule
  (id, plan_id, direction, match_mode, match_expr, replace_tpl, category, priority, seq) VALUES
  (30, 3, 2, 3, '^0([1-9]\d{9})$', '+91$1', 'national',      0, 1),   -- 0 9876543210 → +919876543210
  (31, 3, 2, 3, '^00(\d+)$',       '+$1',   'international', 0, 2),   -- 00 44… → +44…
  (32, 3, 0, 2, '^\+91\d{10}$',    NULL,    'national',      0, 3);   -- already +91 + 10 digits
```

Columns that matter:

| Column | Meaning |
|---|---|
| `direction` | 0 = both, 1 = calling party only, 2 = called party only |
| `match_mode` | 1 = literal equality (no regex), 2 = regex match, 3 = regex match **and** rewrite |
| `match_expr` | the pattern (or the literal for mode 1) |
| `replace_tpl` | required for mode 3; `$1`…`$9` expand to capture groups |
| `category` | optional label set when the rule matches |
| `priority` | higher is tried first |
| `seq` | tie-break within a priority; lower first |

Behaviour to remember:

* Rules are tried in order **`priority DESC`, then `seq ASC`**; the **first** match wins
  and nothing else in that plan is tried.
* A mode-3 rule rewrites the number; modes 1 and 2 only categorise.
* Rewrites happen once. The rewritten number is **not** re-run through the same plan.
* If no rule in the plan matches, the **fallback plan** is tried
  (`na_plan.fallback_plan_id`), up to 4 plans in the chain ([§3.6](#36-chain-plans-with-fallback)).
* If nothing matches anywhere, the number is left as it was and the category stays
  `unknown` (or the entry's category, if the DN entry set one).
* `$0` is not supported; only `$1`–`$9`. A capture group that did not participate expands to nothing.

### 3.6 Chain plans with fallback

```sql
UPDATE na_plan SET fallback_plan_id = 2 WHERE id = 1;   -- local → global-dn
```

* Chain length is capped at **4 plans** (so at most 3 hops). Longer chains, cycles, or a
  fallback to a missing/disabled plan **fail the build** and the old index stays live.
* The typical pattern is a specific local plan that falls back to a broad `global-dn`
  plan — so local members still get classified when the local plan has no opinion.

### 3.7 Route by location (call-source + access network)

You only need this if different places should use different DN-sets. Three small tables
cooperate:

```mermaid
flowchart LR
    P["P-Access-Network-Info<br/>3GPP-E-UTRAN-FDD;<br/>utran-cell-id-3gpp=405870123456789"] -->|"na_pani_rule"| T["token = 40587"]
    CS["call-source<br/>csDelhi (from HSS)"] --> LR
    T --> LR["na_location_rule<br/>(call_source_re, token_re)"]
    LR --> L["location = delhi-lte"]
    L -->|"na_location_map"| D["DN-set: delhi"]
```

**1. Extract a token from PANI** (`na_pani_rule`):

```sql
INSERT INTO na_pani_rule (id, name, access_type_re, param, match_re, token_tpl, priority)
VALUES (2, 'nr-cell', '^3GPP-NR-.*$', 'nrcgi', '^(\d{5})', '$1', 0);
```

* `access_type_re` filters on the text before the first `;` in the header (`NULL` = any).
* `param` is the named header parameter to read (case-insensitive; surrounding quotes are removed).
* `match_re` runs on that parameter's value; `token_tpl` builds the token from its captures.
* Rules are tried by `priority DESC, id`. **The first rule that fully matches wins.**

**2. Turn (call-source, token) into a location** (`na_location_rule`):

```sql
INSERT INTO na_location_rule (id, name, call_source_re, token_re, location, priority) VALUES
  (3, 'delhi-nr',  '^csDelhi$', '^40587$', 'delhi-nr',  10),   -- specific
  (4, 'delhi-any', '^csDelhi$', NULL,      'delhi-any',  0);   -- any token, as long as a PANI rule fired
```

* `call_source_re` / `token_re` of `NULL` mean "any".
* **Important:** a rule with `token_re IS NULL` fires only when a PANI rule actually
  produced a token. With no PANI header (or one nothing recognised) it is skipped
  ([§6](#part-6--gotchas-and-things-that-surprise-people)).
* Rules are tried by `priority DESC, id`; first match wins.
* If **no** location rule matches, the location becomes the **call-source string itself**
  (if there is one), else empty.

**3. Map a location to a DN-set** (`na_location_map`):

```sql
INSERT INTO na_location_map (id, location, dn_set_id) VALUES (4, 'delhi-nr', 1);
```

If the location is not in this table the **default DN-set** is used. Tip: the fallback
location is the raw call-source, so a row `('csMumbai' → mumbai)` makes call-source
alone sufficient for Mumbai subscribers, with no PANI rules at all (this is what the
demo data does).

### 3.8 Handle ported numbers (rn= / npdi)

Nothing to configure for parsing. If the Request-URI looks like
`tel:+911140445250;rn=+911140991111;npdi`, the analysis subject becomes the **routing
number** `+911140991111`. The dialled number is preserved in `mmtel_original_callee`,
the routing number in `mmtel_lrn`, and `mmtel_npdi=yes` is set. A subsequent LNP/ENUM
dip that returns an RN triggers a second analysis on the RN (the pipeline does this
for you in `mod_mmtel.c`).

### 3.9 Change the default DN-set or the global plan

Both live in the singleton row `na_config` (always `id = 1`):

```sql
UPDATE na_config SET default_dn_set_id = 3, global_plan_id = 2 WHERE id = 1;
```

* `global_plan_id` is **mandatory** and must name an **enabled** plan, or the load fails.
* `default_dn_set_id` may be `NULL`: then a number with no mapped location gets *no*
  DN-set and is simply not a member (it goes to the global plan).

### 3.10 Make a change effective

A running node serves from an in-memory snapshot. Editing a table does **nothing by
itself**. Pick the method that matches how you edited.

| Method | When to use | What it does |
|---|---|---|
| **A. Bump the revision** (the normal path) | Scripted/SQL edits | The node's sync thread sees `na_config.revision` ahead of its own and rebuilds. Within `poll-interval` (default 30 s), or ~`debounce-ms` after a Redis hint. |
| **B. `mmtel na-sync`** | You want it now | Runs one sync cycle immediately. **Still gated by the revision** — it does nothing if you did not bump it. |
| **C. `mmtel reload`** | You edited without bumping, or something looks wrong | **Unconditional** full rebuild of everything (module config and number analysis). |
| **D. Redis hint** | Many nodes, want sub-second | Publish to the config channel; nodes sync within `debounce-ms`. Optional — polling is the safety net. |

#### Method A — the full recipe (recommended for SQL tooling)

Do all of it in **one transaction**:

```sql
BEGIN;
  -- 1. your edits, e.g.
  INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern) VALUES (40, 1, 2, '+9111407');

  -- 2. say what changed (pick the narrowest scope that is true)
  INSERT INTO na_change_log (revision, scope, scope_key, changed_at)
  SELECT revision + 1, 'dnset', 'delhi', CURRENT_TIMESTAMP FROM na_config WHERE id = 1;

  -- 3. advance the revision to match
  UPDATE na_config SET revision = revision + 1, updated_at = CURRENT_TIMESTAMP WHERE id = 1;
COMMIT;
```

Choosing `scope`:

| You changed | `scope` | `scope_key` | Node does |
|---|---|---|---|
| Entries/attrs of **existing** DN-sets | `dnset` | the DN-set name (one row per DN-set) | Rebuilds only those DN-sets; shares all the others |
| A plan, plan rule, PANI rule, location rule, location map, `na_config` | `plan` / `location` / `all` | any/NULL | Full rebuild |
| A new DN-set, a renamed/disabled DN-set | anything | — | The scoped path refuses it and falls back to a full rebuild automatically |

When in doubt use `all`. Over-rebuilding costs CPU; under-rebuilding costs a misroute
([§5.7](#57-fail-safe-rules-in-change-detection)).

Rules the log must obey:

* `revision` is the **primary key** — it must be unique and strictly increasing, and the
  value you write to the log must equal the value you set in `na_config.revision`.
* Write **both** in the same transaction as your data edits, so a node never sees the
  revision before the data.
* Do not delete log rows casually: if the node's revision is older than the oldest
  surviving log row it falls back to a full rebuild — safe, just slower
  ([§5.6](#56-the-sync-thread-in-detail)).

**What if you bump the revision but write no log row?** Still correct: the node finds
no usable delta and does a full rebuild. (And if you write a log row but forget the
bump, **nothing happens** — the node only compares `na_config.revision`.)

#### Method B / C — commands

```
fs_cli> mmtel na-sync          # revision-gated, immediate
+OK synced
fs_cli> mmtel reload           # unconditional
+OK reloaded
```

On failure: `-ERR sync failed (<reason>), kept previous index` / `-ERR reload failed
(<reason>), kept previous config`. In both cases the **old index keeps serving calls**
([§5.8](#58-fail-closed-behaviour)).

> `mmtel na-sync` and `mmtel cfg-sync` are the same command internally: each runs one
> full sync cycle (module config first, then number analysis).

#### Method D — Redis hint

```bash
redis-cli publish mmtel:invalidate 2
```

* Publish to the **`<config>`** channel (default `mmtel:invalidate`), **not** to
  `mmtel:na:invalidate` — the node subscribes only to the config channel.
* The payload is ignored entirely; it only means "check the database now".
* It is an accelerator, never the source of truth. If the message is lost, the next poll
  catches the change.

#### Confirm it worked

```
fs_cli> mmtel status
number-analysis revision: 2                 ← what this node is serving
dn-set delhi: 4 entries (plan local, built@rev 2)
sync: thread=running subscriber=up last-sync-age=3s cycles=… rebuilds=… failures=0 fail-run=0 last-error=(none)
fs_cli> mmtel analyze <a number the change should affect> …
```

`number-analysis revision` is the revision this node actually applied. After a *scoped*
rebuild it is the highest revision in the log rows it consumed, which may be lower than
`na_config.revision` if more commits landed meanwhile — the next cycle closes the gap.
Per DN-set, `built@rev` tells you when each set was last rebuilt (untouched sets keep an
old value; that is normal, not stale).

### 3.11 Use the web portal (mmtel_portal)

The Yii2 portal (`mmtel_portal`) has screens for each `na_*` table under *Number
Analysis*: Config, Plans, Plan Rules, DN-Sets, DN Entries, Entry Attributes, PANI Rules,
Location Rules, Location Map, Change Log. Saves are wrapped in a transaction and written
to the portal's audit log; ids are generated for you.

**To make portal edits live immediately** (otherwise nodes catch up by polling):

1. Open *Apply*, tick the nodes (registered FreeSWITCH instances).
2. Run the normal Apply (`mmtel cfg-sync`); use **Force reload** (`mmtel reload`) only if a node looks wrong.

> **How portal edits reach the nodes.** Every save or delete of an `na_*` record (via
> `NaChangeBehavior`) bumps `na_config.revision` and writes an `na_change_log` row in the
> same transaction as the edit. DN entry and attribute edits are logged with scope
> `dnset` and the set's name (a cheap scoped rebuild); moving an entry between sets and
> every other table are logged as `all`. So nodes pick the change up on their own within
> `poll-interval`, and the default Apply (`mmtel cfg-sync`) applies it immediately. Force
> reload (`mmtel reload`) remains the unconditional fallback. Check with `mmtel status`.
> Portal versions before this behaviour only bumped each row's own `revision` and needed
> Force reload.

### 3.12 Use PostgreSQL or MySQL instead of SQLite

* Create the tables with `sql/na_schema.sql` (portable DDL: no ENUM, JSONB, arrays or
  partial indexes).
* Load data with statements adapted from `sql/na_sample.sql` (drop SQLite-isms).
* Set the DSN to a FreeSWITCH `switch_cache_db` ODBC DSN: `odbc://dsn:user:pass`.
* The module issues only plain `SELECT`s. The account it uses needs `SELECT` on the
  `na_*` tables and nothing else.

### 3.13 Migrate a legacy XML `<number-analysis>` block

```bash
python3 tools/na_convert.py docs/samples/mmtel-number-analysis-legacy.xml > na.sql
sqlite3 /var/lib/mmtel/na.db < sql/na_schema.sql
sqlite3 /var/lib/mmtel/na.db < na.sql
```

Every migrated priority is 0, so behaviour matches the XML, with one deliberate
improvement: every plan gets `fallback_plan_id` pointing at the plan named `global-dn`
(which must exist; the converter aborts otherwise). It also aborts if a `<dn file="…">`
cannot be read, so a migration is never silently incomplete.

### 3.14 Check for hidden priority masking (lint)

A **priority is an override**. A short prefix with a high priority beats a longer, more
specific prefix with a lower one — legal, but easy to do by accident and invisible until
a call misroutes. Lint finds it:

```bash
sqlite3 /var/lib/mmtel/na.db < sql/na_lint.sql      # or: psql -f / mysql <
```

**An empty result is a pass.** Each row names a shorter prefix (`masking_*`) whose higher
priority hides a longer entry (`masked_*`) in the same DN-set. It checks exact/prefix
entries only. Run it on every provisioning commit or in CI.

### 3.15 Find out why a number went where it did

```
fs_cli> mmtel analyze +911140445250 called call-source=csDelhi pani=<…> candidates
```

Add `candidates` to see **every structure that produced a match** and who won. Then read
the first line field by field ([§4.7](#47-the-analyze-command)). The usual suspects:

| Symptom | Likely cause |
|---|---|
| Wrong DN-set (`dn_set=default`) | Location resolved to something not in `na_location_map`; or no PANI so token rules were skipped ([§3.7](#37-route-by-location-call-source--access-network)) |
| `member=0` for a number you added | Format mismatch (`+` or no `+`), wrong DN-set, entry `enabled=0`, or you forgot to make it effective |
| Longer prefix not winning | A shorter prefix has higher `priority` — run the lint ([§3.14](#314-check-for-hidden-priority-masking-lint)) |
| Regex entry never wins | `specificity` is 0 and a prefix of equal priority exists |
| `category=unknown` | No plan rule (and no DN-entry category) matched; check `direction` and the fallback chain |
| Edit ignored | Revision not bumped ([§3.10](#310-make-a-change-effective)); look at `mmtel status` |

---

## Part 4 — Reference

### 4.1 Bootstrap XML

```xml
<number-analysis>
  <db dsn="sqlite:///var/lib/mmtel/na.db"
      poll-interval="30"
      debounce-ms="1000"
      channel="mmtel:na:invalidate"/>
</number-analysis>
```

| Attribute | Default | Meaning |
|---|---|---|
| `dsn` | **required** | `sqlite:///absolute/path` or `odbc://dsn:user:pass`. Omitting `<db dsn>` inside `<number-analysis>` is a hard error. |
| `poll-interval` | 30 (seconds) | Revision poll. `0` disables polling (the thread then only wakes for Redis hints — only sensible in test rigs). Negative values become 30. |
| `debounce-ms` | 1000 | After a Redis hint, wait this long before syncing. |
| `channel` | `mmtel:na:invalidate` | Parsed and stored but **not subscribed to** — see [§3.10 D](#310-make-a-change-effective). |

* The whole `<number-analysis>` element is optional **for the sync thread**, but the
  call pipeline needs it: with no analysis available a call is hung up with
  `NORMAL_TEMPORARY_FAILURE` (`mmtel: no config/number-analysis available`).
* The sync thread has **one** poll timer for the whole module: it sleeps for the
  **shorter** of the number-analysis and `<config>` poll intervals (a zero never wins),
  and uses the **shorter** of the two debounces.
* The DSN is read from the module's current configuration generation each cycle, so
  `mmtel reload` can change it.

### 4.2 Pre-parsing the input

The input may be a SIP URI, a `tel:` URI, a name-addr in `<…>`, or bare digits. The
pre-parser, in order:

1. Cut everything from the first `@`.
2. Skip leading `<` and spaces.
3. Remove a leading `sips:`, `sip:` or `tel:`.
4. Split off URI parameters at `;`.
5. From the user part keep **digits and a `+` only if it is the very first character**.
   Everything else (`-`, `.`, `(`, `)`, `*`, `#`, letters, internal `+`) is dropped.
6. From the parameters: `rn=<value>` → routing number (cleaned the same way);
   `npdi…` (prefix match, case-insensitive) → npdi flag.

Subject = routing number if present, otherwise the cleaned dialled digits.
Maximum 63 digits (`MM_NUM` = 64 incl. NUL); longer input is truncated.

### 4.3 Table reference

Column widths are the declared schema widths; the module loads values into buffers one
byte wider, so a full-width value is **not** truncated.

#### `na_config` — singleton (always `id = 1`)

| Column | Type | Notes |
|---|---|---|
| `id` | SMALLINT PK | Must be 1. |
| `revision` | BIGINT | **The change signal.** Nodes rebuild when this exceeds their own. |
| `default_dn_set_id` | BIGINT NULL | DN-set for numbers whose location is unmapped. No FK; validated at load. |
| `global_plan_id` | BIGINT NOT NULL | Plan for non-members, and for members whose plan is missing. No FK; load fails if it names no enabled plan. |
| `updated_at` | TIMESTAMP | Informational. |

#### `na_plan`

| Column | Notes |
|---|---|
| `id` PK, `name` UNIQUE (≤64) | |
| `fallback_plan_id` NULL | Next plan when no rule matches. Cycles, dangling ids and chains > 4 plans are rejected. |
| `enabled` (default 1) | Disabled plans are not loaded; referencing one is a build error. |
| `revision` | Informational per-row counter (the module does not read it). |

#### `na_plan_rule`

| Column | Notes |
|---|---|
| `plan_id` | Owning plan. |
| `direction` | 0 both / 1 calling / 2 called. |
| `match_mode` | 1 literal equality · 2 regex · 3 regex + rewrite. |
| `match_expr` (≤256) | Required, non-empty. Regex (PCRE) unless mode 1. |
| `replace_tpl` (≤256) | Required for mode 3. `$1`–`$9`. |
| `category` (≤64) | Optional. |
| `priority` (default 0), `seq` (required) | Order: `priority DESC, seq ASC`. |
| `enabled`, `revision` | As above. |

The reported `rule=` index in `analyze` is the rule's position **after** that ordering,
within the plan that matched (0-based), not its `id`.

#### `na_dn_set`

`id`, `name` (UNIQUE ≤64), `plan_id` (the plan its members use — must exist and be enabled), `enabled`, `revision`.

#### `na_dn_entry`

| Column | Notes |
|---|---|
| `dn_set_id` | Owning set. |
| `match_type` | 1 exact · 2 prefix · 3 range · 4 regex. Anything else fails the build. |
| `pattern` (≤64) | Exact string / prefix / regex. Required for types 1, 2, 4. Exact and prefix must contain only `0-9` and `+`. |
| `range_start`, `range_end` (≤24) | Required for type 3. Digits; a leading `+` is tolerated and stripped. Must satisfy start ≤ end. |
| `priority` (default 0) | Higher wins first. |
| `specificity` (default 0) | Regex only: used as the match length in tie-breaking. |
| `rewrite_mode` (0/1/2), `rewrite_tpl` (≤128) | See [§3.4](#34-rewrite-a-number-when-it-matches-a-dn-entry). |
| `category` (≤64) | Sets the result category (a plan rule may override it). |
| `tags` (≤255) | Exported verbatim as `mmtel_dn_tags`. |
| `remarks` (≤255) | Operator note; never read. |
| `enabled`, `revision` | `enabled = 0` hides the entry. |

Entries are loaded `ORDER BY id`, and the build **requires strictly ascending ids** within
a DN-set (it fails loudly otherwise). Duplicate `exact` patterns are legal; the better
one by the ordering rule wins, never insertion order.

#### `na_dn_entry_attr`

PK `(entry_id, akey)`, `akey` ≤64, `avalue` ≤255. One row per metadata pair. Exported as
`mmtel_meta_<sanitised akey>`; max 8 per entry, ordered by `akey`.

#### `na_pani_rule`

| Column | Notes |
|---|---|
| `name` UNIQUE | |
| `access_type_re` (≤128) NULL | Regex on the access-type text; NULL = any. |
| `param` | Header parameter to read. Required. |
| `match_re` (≤256) | Regex on the parameter value. Required. |
| `token_tpl` (≤64) | Token template using `$1`–`$9` from `match_re`. Required (non-empty). |
| `priority`, `enabled` | Order `priority DESC, id`. |

#### `na_location_rule`

`name` UNIQUE; `call_source_re` (≤128, NULL = any); `token_re` (≤128, NULL = "any, but only if a PANI rule fired"); `location` (required, ≤64); `priority`; `enabled`. Order `priority DESC, id`.

#### `na_location_map`

`location` UNIQUE → `dn_set_id`. There is **no `enabled` column**: every row is always loaded, and one pointing at an unknown or disabled DN-set fails the entire build.

#### `na_change_log`

PK `revision`; `scope` ∈ `dnset|plan|location|all` (anything unrecognised = full rebuild); `scope_key` (DN-set name for `dnset`, else NULL); `changed_at`.

### 4.4 Matching tiers and the ordering rule

Within a DN-set, a number is tested against four structures and the best candidate wins:

| Tier | `match_type` | Structure | Cost |
|---|---|---|---|
| Exact | 1 | hash on the full string | O(1) |
| Prefix | 2 | digit trie (11 symbols: `0-9`, `+`) | O(digits) |
| Range | 3 | sorted disjoint segments | O(log n) |
| Regex | 4 | list, scanned | O(regex count) |

**Ordering:** `priority` **DESC**, then `match_len` **DESC**, then `id` **ASC**.

`match_len` is: the pattern length (exact, prefix); the number of leading digits the two
bounds share (range — `911140445200`/`…299` → 10); the entry's `specificity` (regex).

### 4.5 Template expansion

Used for PANI `token_tpl`, plan `replace_tpl` and DN `rewrite_tpl`:

* `$1`…`$9` → the corresponding capture group; unmatched or out-of-range → empty.
* Everything else is literal (including `+`).
* Output is truncated to the buffer (63 characters for numbers, 63 for tokens).

### 4.6 Hard limits

| Limit | Value | Behaviour when exceeded |
|---|---|---|
| Digits in a subject / result | 63 | truncated |
| Plan fallback chain | 4 plans | **build fails** |
| DN attributes exported per entry | 8 | extras dropped + warning |
| `tags` exported | 255 chars | truncated |
| Candidates shown by `analyze … candidates` | 32 | list cut |
| Regex match limit | 100 000 steps, 1 000 recursion | the match **fails** (treated as no-match) instead of hanging the call |
| Capture groups usable | 9 (`$1`–`$9`) | |
| Dirty DN-sets tracked for a scoped rebuild | 64 | full rebuild |
| Range value | fits in unsigned 64-bit (≈19 digits; E.164 max is 15) | |
| `scope_key` | ≤ 64 chars | longer = full rebuild |

### 4.7 The `analyze` command

```
mmtel analyze <number> [calling|called] [call-source=<cs>] [pani=<header>] [candidates]
```

Default direction is `called`. Output line 1:

```
number=<input> digits=<cleaned dialled> lrn=<rn> npdi=<0|1> location=<resolved> dn_set=<set used> member=<0|1> plan=<plan that produced the match, or the last one tried> rule=<index or -1> normalized=<result number> category=<category>
```

Then either `winner: entry_id=… priority=… match_type=exact|prefix|range|regex tags=…` plus
`meta: key=value` lines, or `winner: (no DN entry matched)`. With `candidates`: one
`candidate:` line per structure that matched (plus every matching regex) with the winner
flagged, and the ordering rule. Unlike the live lookup, this **runs every regex**, so you
can see candidates that lose.

`rule=-1` means no plan rule matched anywhere.

### 4.8 Other commands and the log

| Command | Purpose |
|---|---|
| `mmtel status` | Index revision, per-DN-set sizes and `built@rev`, default set, global plan, and the sync line. |
| `mmtel na-sync` / `mmtel cfg-sync` | One revision-gated sync cycle. |
| `mmtel reload` | Unconditional full rebuild (also `reload mod_mmtel`). |
| `mmtel resolve <number> …` | Analysis plus the LNP/ENUM dip. |

**Sync line fields:** `thread` (running/stopped), `subscriber` (up/down — the Redis
listener), `last-sync-age` (seconds since the last *successful* cycle; **this is the number to
alert on** — it is how far behind the database a node may be; `never` = no success since load), `cycles`, `rebuilds`, `failures`, `fail-run` (consecutive failures), `last-error`.

**Log lines** (all prefixed `mmtel:`):

| Level | Message | Meaning |
|---|---|---|
| NOTICE | `number-analysis resynced, revision A -> B (db at C)` | A rebuild was published. B may be < C after a scoped rebuild. |
| INFO | `scoped rebuild declined (<why>), rebuilding everything` | Normal fallback to a full rebuild. |
| DEBUG→WARNING | `sync failed (N in a row): <err>` | Debug for the first two, **WARNING from the third consecutive failure**. The old index is still serving. |
| WARNING | `dn entry N has K attributes, injecting the first 8` | Attribute cap hit. |

### 4.9 Build-time validation errors

A failed build **never** replaces the live index. These are the messages you can see:

| Message (abridged) | Cause |
|---|---|
| `no dsn configured` / `cannot open dsn '…'` | DSN missing or unreachable |
| `na_config read failed` / `na_config row missing or global_plan_id unset` | Table missing, or no row with `id = 1` |
| `no enabled plans` | Every plan disabled/absent |
| `na_config.global_plan_id N matches no enabled plan` | |
| `plan 'x' falls back to unknown plan id N` | Fallback to missing/disabled plan |
| `plan 'x' has a cyclic or dangling fallback chain` | A→B→A etc. |
| `plan 'x' starts a fallback chain longer than 4 plans …` | |
| `plan 'x': rule N has an empty match_expr` | |
| `plan 'x': substitute rule '…' has no replace_tpl` | mode 3 without a template |
| `bad regex '…' at offset N: …` | Any regex in a plan rule, DN entry, PANI or location rule |
| `dn-set 'x' references unknown plan id N` | DN-set's plan missing/disabled |
| `dn-set 'x': exact/prefix/regex entry N has no pattern` | |
| `dn-set 'x': prefix '…' contains an invalid character` | anything but `0-9` and `+` |
| `dn-set 'x': range entry N missing a bound` / `is inverted (a > b)` | |
| `dn-set 'x': entry N has unknown match_type M` | |
| `… invalid rewrite_mode` / `rewrite_mode 1\|2 requires a rewrite_tpl` / `rewrite_mode 2 … requires match_type regex` | |
| `dn-set 'x': entries are not in ascending id order` | duplicate ids / loader order broken |
| `location 'x' maps to unknown or disabled dn-set id N` | `na_location_map` points at a missing/disabled set |
| `na_pani_rule N needs param, match_re and token_tpl` | |
| `na_location_rule N has no location` | |
| (scoped path) `dirty dn-set 'x' is not an enabled dn-set any more`, `dn-set 'x' is not dirty but the previous snapshot does not have it`, `adopted dn-set 'x' references plan id N, which no longer exists` | The scoped rebuild cannot express the change → automatic full rebuild |

> The default DN-set id in `na_config` is **not** validated for existence: if
> `default_dn_set_id` names a missing or disabled set it is silently treated as "no
> default" rather than failing the build.

### 4.10 Channel variables produced

Set on the call by the pipeline:

| Variable | Value |
|---|---|
| `mmtel_caller_e164` / `mmtel_callee_e164` | normalised caller / callee |
| `mmtel_caller_category` / `mmtel_call_category` | category of caller / callee |
| `mmtel_original_callee` | dialled digits of the callee (before `rn=` / rewriting) |
| `mmtel_lrn`, `mmtel_npdi` | routing number; `yes` or empty |
| `mmtel_user_location`, `mmtel_dn_set` | resolved location and DN-set (callee side) |
| `mmtel_dn_tags`, `mmtel_dn_priority`, `mmtel_dn_entry_id`, `mmtel_dn_match_type` | winning DN entry of the **callee** (only when one matched) |
| `mmtel_meta_<key>` | callee entry attributes (only when one matched) |

DN metadata is exported for the callee only; the caller contributes just the normalised
number and category.

### 4.11 Source inputs

| Input | Taken from |
|---|---|
| Caller | `mmtel_pai`, else `caller_id_number`, else `anonymous` |
| Callee | `mmtel_req_uri`, else `sip_req_uri`, else `destination_number` |
| PANI | `mmtel_pani`, else `sip_h_P-Access-Network-Info` |
| Call-source | The subscriber's profile: `<call-source>` (HSS UDA XML; see `HSS_UDA_MMTEL_XML.md`) |

### 4.12 Files

| File | Role |
|---|---|
| `sql/na_schema.sql` | Portable DDL |
| `sql/na_init.sql` | Idempotent DDL + demo data (SQLite) |
| `sql/na_sample.sql` | Demo data only, plain `INSERT` |
| `sql/na_lint.sql` | Priority-masking lint |
| `tools/na_convert.py` | Legacy XML → SQL |
| `src/mm_analysis.c` | Pipeline: pre-parse, location, DN lookup, plans, snapshot swap |
| `src/mm_na_db.c` | SQL loader, revision probe, change-log reader |
| `src/mm_na_index.c` | Index build, validation, copy-on-write |
| `src/mm_na_match.c` | Ordering, trie, range flattening, cycle check |
| `src/mm_na_scope.c` | Change-log → dirty set |
| `src/mm_sync.c` | Background sync thread |
| `tests/unit/test_na_*.c`, `tests/sql/*.sh` | Unit and integration tests |

---

## Part 5 — How it works internally

### 5.1 Two phases: load and serve

* **Load/sync (off the call path):** read the tables with plain `SELECT`s, validate,
  compile all regexes, build the index structures, then atomically publish.
* **Serve (on the call path):** take a reference on the current snapshot, run the
  pipeline against memory only, release. **No SQL and no locks (beyond a pointer
  swap) are touched while a call is being analysed.**

### 5.2 Stage by stage

`mm_analysis_run()` does, in order:

1. **Acquire** the current snapshot (reference counted).
2. **Pre-parse** ([§4.2](#42-pre-parsing-the-input)); subject = `rn` if present.
3. **Resolve location** (`resolve_location`):
   * *PANI stage* — skipped entirely if there is no PANI header. Otherwise, rules in
     `priority DESC, id` order: split the header into access-type + the rule's named
     parameter; skip if the parameter is absent, if `access_type_re` is set and does not
     match, or if `match_re` does not match the value. The first rule that passes
     builds the **token** from `token_tpl` and stops the loop; a rule that passes the
     match but has no usable captures yields an empty token but still counts as "a PANI
     rule fired".
   * *Location-rule stage* — rules in `priority DESC, id` order; a rule applies if its
     `call_source_re` (when set) matches the call-source (`""` if none), and: a rule
     with `token_re IS NULL` additionally requires that a PANI rule fired; a rule with a
     `token_re` requires it to match the token (an empty token if none fired). First
     match yields the location.
   * *Fallback* — no rule matched: location = the call-source string, if non-empty.
4. **Pick the DN-set** — `na_location_map[location]`; if absent, the default set.
   *(That is why the demo's `csDelhi` call without PANI lands in `default`: the
   location falls back to the call-source `csDelhi`, which is not in the map.)*
5. **DN lookup** (`mm_na_dnset_lookup`) on the **subject** (not the rewritten number);
   set `member`. For a winner: record entry id/priority/type, tags, category, attributes
   (copied into the result so it stays valid after the snapshot is released), then apply
   the optional DN rewrite (mode 1 literal; mode 2 regex-substitute) to the result number.
6. **Pick the plan** — the winner's DN-set's plan (resolved by **id** against the
   current snapshot), else the global plan.
7. **Apply plans** (`apply_plan`) in a loop: for each plan, test its rules in order,
   skipping rules whose `direction` does not match; the first match applies its rewrite
   (mode 3) and category and ends the loop. No match → `plan->fallback`. At most 4 plans.
   The result's `plan` field records the plan that matched, or the last plan tried.
8. **Release** the snapshot.

Note the two subjects: the DN lookup (step 5) sees the dialled digits / routing number
**before any rewriting**; plan rules (step 7) see the **already DN-rewritten** number.

### 5.3 What is in the snapshot

```
mm_na_index_t  (one snapshot, one memory pool, refcounted)
├─ revision                                  (watermark this snapshot represents)
├─ plans[]          each: id, name, fallback*, rules[] (compiled regex)
├─ global_plan*
├─ panis[], locrules[]                       (compiled regex)
├─ dnsets   hash: name → dn-set index
├─ locmap   hash: location → dn-set index
├─ default_set*
└─ sets[] ──► mm_na_dnset_idx_t  (own pool, own refcount)   ◄── copy-on-write unit
              ├─ exact   hash  pattern → entry
              ├─ trie    prefix → best key
              ├─ ranges  sorted, disjoint segments → best key
              ├─ regex_entries[]   (compiled)
              └─ entries[]   sorted by id (payloads: tags, attrs, rewrite…)
```

* The **trie** is uncompressed over 11 symbols. Each node stores the best key for a
  prefix that ends there; lookup walks the whole number collecting the best key across
  every prefix passed — it cannot stop at the longest, because a shorter prefix may
  carry a higher priority.
* **Ranges** are flattened at build time: overlapping ranges are cut into disjoint
  segments, each carrying the single winning key for that span, then binary-searched.
  A losing range is genuinely gone from the index.
* The trie and range tables hold only small keys; the payload is recovered by a binary
  search on `entries[]` by id (hence the required ascending-id order).
* Regexes carry match limits so a pathological pattern fails its match rather than
  hanging a session thread.

### 5.4 How the winner is chosen

`mm_na_better(a, b)`: higher `priority` wins; else greater `match_len`; else the lower
`id`. Applied inside each structure when entries collide and again across structures.
Regex entries are scanned in load order, and any regex that **cannot** beat the current
best is skipped without being executed — so regex cost only appears when it could win.

Consequences worth internalising:

* `priority` is absolute: it beats specificity. That is the point of it, and the source
  of the masking trap ([§3.14](#314-check-for-hidden-priority-masking-lint)).
* Equal everything → lowest `id` wins, deterministically.

### 5.5 Snapshots, reference counts and publishing

Three structures are reference-counted:

| What | Held by | Freed when |
|---|---|---|
| Snapshot | every in-flight call + the "current" pointer | last reference drops; freed **outside** the lock |
| DN-set index | every snapshot that includes it | last snapshot holding it is destroyed |
| Config generation | the module | mirrors the snapshot model |

Publishing is a pointer swap under one mutex: `cur = new; unref(old)`. A call that began
on the old snapshot finishes on it; the old one is destroyed by whichever thread drops
the last reference. The mutex is never held across a database query, an index build or
call processing.

**Copy-on-write rebuild.** For a `dnset`-scoped change, only the dirty DN-sets are rebuilt;
every other DN-set is adopted by bumping its refcount — sharing, not copying. This is
what makes a one-number change cheap even with millions of entries elsewhere. Plans, PANI
and location rules are small and always rebuilt, which is why a DN-set stores a **plan
id** and not a plan pointer: an adopted set outlives the snapshot that built it, so a
pointer into that snapshot's pool would dangle.

### 5.6 The sync thread in detail

One thread for the whole module (`mm_sync.c`). Each cycle:

1. **Config phase** — compare `cfg_config.revision`; reload module config if behind
   (this may swap in a new `na_dsn`, which is why it runs first).
2. **Number-analysis phase:**
   1. Read `na_config.revision` (one tiny query). If `db ≤ mine` → done.
   2. Read the change log (`mm_na_db_changes`):
      * If the log is empty, or its oldest row is newer than `mine + 1` (older rows
        were pruned), mark **full**. *(`min == mine + 1` is the normal "one commit
        behind" case and does narrow.)*
      * Otherwise fold every row with `revision > mine` into a dirty set.
   3. If not full: try the **scoped rebuild** for the dirty DN-sets, claiming only the
      **highest revision actually read** (never `na_config.revision`, which provisioning
      may have advanced mid-cycle — claiming that would lose the change permanently).
   4. If the scoped path refuses, or the set was full: **full rebuild**.
3. **Bookkeeping** — update the counters shown by `mmtel status`.

The thread sleeps for the poll interval, or until a Redis hint arms the debounce timer.
The debounce is **leading-edge**: the first hint sets a deadline; later hints inside the
window do **not** push it back, so a steady stream of hints cannot starve the rebuild.
The Redis payload is deliberately ignored — a future message format can never be a
correctness dependency.

The config phase and the number-analysis phase fail independently (they may use
different databases); a config failure does not stop the number-analysis phase. The cycle
reports failure if either failed.

### 5.7 Fail-safe rules in change detection

`mm_na_scope_add` narrows only a `dnset` row with a usable name. Everything else —
`plan`, `location`, `all`, a NULL/empty key, a key ≥ 65 chars, an **unrecognised scope**
(say, from a newer provisioning system), or more than 64 distinct DN-sets — promotes the
whole batch to a full rebuild, one-way. **The log is a hint about granularity, never the
source of truth for content**: the actual rows always come from the tables. Over-rebuilding
costs CPU; under-rebuilding is a misroute, so the code always chooses the former.

### 5.8 Fail-closed behaviour

* A build is performed **entirely off to the side**; the live index is touched only by the
  final pointer swap, and only on success.
* On any error — unreachable database, bad regex, dangling plan, cycle — the previous
  index continues to serve, the error is recorded in `last-error`, and the log escalates
  to WARNING after three consecutive failures.
* At **startup** there is no previous index to fall back on, so a failed
  number-analysis build makes the whole module fail to load
  (`mmtel: config load failed: <reason>` in the log). Fix the database and load the module again.
  (If `<number-analysis>` is simply absent from `mmtel.conf.xml`, the module loads but every
  call is hung up with `NORMAL_TEMPORARY_FAILURE`.)
* Staleness is the only cost of a failure: watch `last-sync-age`.

### 5.9 What the database column `revision` on each row is for

Each table has a per-row `revision` column. **The module never reads it.** The loader
selects no `revision` except `na_config.revision`. The per-row counters are bookkeeping
for provisioning tools (the portal increments the row's own counter on save).

### 5.10 Threading summary

| Thread | Touches | Synchronised by |
|---|---|---|
| Session threads (calls) | read snapshot | refcount under the swap mutex |
| Sync thread | builds new snapshots, publishes | swap mutex (pointer only); `na_set_lock` for DN-set refcounts |
| CLI (`mmtel analyze`, `na-sync`) | read / run a sync cycle | same as above |

---

## Part 6 — Gotchas and things that surprise people

1. **Editing tables is not enough.** The node serves from memory; changes apply only after
   a revision bump + sync, or `mmtel reload` ([§3.10](#310-make-a-change-effective)).
2. **A change-log row without a revision bump is ignored.** Nodes only compare
   `na_config.revision`. The reverse (bump, no log row) is safe — it just causes a full rebuild.
3. **Edits made outside the portal need the revision bump themselves.** The portal does it
   automatically (`NaChangeBehavior`); your own SQL does not ([§3.10](#310-make-a-change-effective)).
4. **`+` matters for exact/prefix/regex, not for ranges.** The trie and hash treat `+` as a
   real character; ranges strip a leading `+` and compare numerically. A prefix `9111`
   will not match the subject `+9111…`. Pick one number format and use it consistently.
5. **Ranges compare numerically and have no length check.** The value `150` is "inside"
   `100–199`; leading zeros disappear in the conversion.
6. **A `NULL token_re` location rule is not a pure call-source fallback.** It fires only
   when a PANI rule produced a token. With no PANI header, the only fallback is the raw
   call-source string looked up in `na_location_map`.
7. **Unmapped location → default DN-set**, silently. If the location string has no
   `na_location_map` row, the number is analysed against the default set — easy to mistake
   for "the DN entry doesn't work".
8. **`priority` beats specificity.** Use the lint ([§3.14](#314-check-for-hidden-priority-masking-lint)).
9. **Regex DN entries need `specificity`.** Default 0 loses every tie to a same-priority prefix.
10. **The DN lookup sees pre-rewrite digits; plan rules see post-DN-rewrite digits.** A plan
    rule that normalises `00…` → `+…` does **not** change what the DN lookup matched.
11. **Plan rewrites run once.** The rewritten number is not re-tested against the plan.
12. **`na_location_map` has no `enabled` flag** and a dangling row fails the whole build.
    Likewise, disabling a DN-set that anything points at fails the build — fix the
    pointers first.
13. **A dangling `default_dn_set_id` is silent** (treated as no default), unlike every other
    dangling reference.
14. **IDs are not generated** by the schema; supply them when inserting by hand.
15. **Attribute cap = 8**, and attribute keys are sanitised (`a-b` → `a_b`).
16. **DN metadata is exported only for the callee**, not the caller.
17. **Poll `0` is for test rigs only** — it removes the safety net for a lost Redis message.
18. **`channel=` on `<number-analysis><db>` does nothing.** Publish to the `<config>` channel.
19. **Doc drift in the older guides.** `CONFIGURATION.md` says a debounce window is
    "extended" by later signals and lists only `match_mode` 2/3; the code uses a leading-edge
    window that is never extended, and also supports `match_mode = 1` (literal equality).
    `na_change_log` is described there as "not read by Part 1" — it **is** read now (by the
    sync thread). This guide follows the code.
20. **`rule=` in `analyze` is a position, not an id**, and is relative to the plan named
    in `plan=`.
