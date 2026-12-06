# mod_mmtel — Installation, Configuration & Commissioning

**Audience:** anyone who has a clean Linux server and needs a working MMTel
Application Server (FreeSWITCH + `mod_diameter` + `mod_mmtel` + the
configuration portal), configured and *proven* with packet captures.

**Goal of this document:** follow it top to bottom and finish with (1) a running
FreeSWITCH node loaded with both modules, (2) a populated configuration
database that you can edit from the web portal, (3) a passing regression run in
which every MMTel feature has produced a pcap you can inspect (§§ 11–14).

**Related:** parameter reference in [CONFIGURATION.md](CONFIGURATION.md);
feature behaviour and call flows in [FEATURES.md](FEATURES.md); design in
[ARCHITECTURE.md](ARCHITECTURE.md); Sh profile XML in
[HSS_UDA_MMTEL_XML.md](HSS_UDA_MMTEL_XML.md); portal internals in
[`../../mmtel_portal/docs/DEPLOYMENT.md`](../../mmtel_portal/docs/DEPLOYMENT.md).

> **Conventions.** `$REPO` is the directory that contains `mod_mmtel/`,
> `mod_diameter/` and `mmtel_portal/` (the `mod_IMS` checkout). FreeSWITCH is
> assumed at `/usr/local/freeswitch`. Commands prefixed `fs_cli>` are typed at
> `/usr/local/freeswitch/bin/fs_cli`.
>
> **What was verified.** On the reference box (Ubuntu 22.04, FreeSWITCH
> 1.10.11, PHP 8.1, tshark 3.6.2) the following were executed while writing this
> document: the portal migrations + RBAC seeding + sample import (§ 6.2, § 7), the
> portal login page, and the whole regression/pcap procedure of §§ 12–14
> (`run_with_pcap.sh`, `pcap_summary.sh`). Building FreeSWITCH from source (§ 3),
> the S-CSCF iFC (§ 8.3) and real HSS/OCS peers depend on your environment and are
> described, not executed.

---

## 1. What you are installing

```
                         ┌────────────────────────── one FreeSWITCH node ──────────────────────────┐
 S-CSCF ──ISC (SIP)────► │ mod_sofia ─► dialplan ─► mmtel_inbound ─► mod_mmtel ──► Redis (state)   │
 (Kamailio)  ◄───────────│  profile "isc"                              │  │                         │
                         │                                             │  └─ config + number-analysis DBs (SQLite/ODBC)
                         │                              mod_diameter ◄─┘                             │
                         └───────────────────────────────┬─────────────────────────────────────────┘
                                                         │ Diameter (freeDiameter)
                                             HSS (Sh) ◄─┤├─► OCS (Ro) ├─► CDF (Rf, optional)

 Operator ─► mmtel_portal (Yii2/PHP) ─► same config DBs ──ESL (8021) "mmtel cfg-sync"──► FreeSWITCH
```

| Component | What it is | Where its configuration lives |
|---|---|---|
| FreeSWITCH | SIP/media engine, hosts the modules | `conf/` XML (static) |
| `mod_diameter` | embeds freeDiameter; Sh/Ro/Rf client | `diameter.conf.xml` + freeDiameter core file (static) |
| `mod_mmtel` | the MMTel AS (CDIV, CB, OIP/OIR, CW, CONF, AoC, MWI, SCC-AS/SRVCC, ECT, STIR, LI, …) | `mmtel.conf.xml` bootstrap stub (static) + **config DB** + **number-analysis DB** |
| Redis | subscriber-profile cache, registration, anchor and dialog state, config last-good cache | its own server |
| config DB / NA DB | `cfg_*` and `na_*` tables (SQLite file, or ODBC) | edited by the portal or by SQL |
| `mmtel_portal` | web UI to edit both databases and push `mmtel cfg-sync` to nodes | `config/*.php` (static) |
| HSS / OCS / S-CSCF | external network elements | not part of this repo (a scripted HSS/OCS peer is used for tests) |

### 1.1 Static vs database-driven configuration — the one rule

| Kind | Where | Changes take effect | Edited with |
|---|---|---|---|
| **Static (bootstrap)** | `mmtel.conf.xml`: `redis-*`, `<ha>`, `<config><db dsn>`, `<number-analysis><db dsn>`; `diameter.conf.xml`; freeDiameter core file; FreeSWITCH `modules.conf`, `sofia.conf` profiles, dialplan, `event_socket.conf`; portal `config/*.php` | **restart** of FreeSWITCH (or portal) | text editor |
| **Database (business config)** | every other mod_mmtel parameter: `cfg_*` tables (`settings`, `media`, `conference`, `registration`, `identity`, `emergency`, `priority`, `roaming`, `lawful-intercept`, `stir`, `im-ssf`, `ics`, `hook`) and `na_*` tables (numbering plans, DN sets, PANI/location) | **hot**: `mmtel cfg-sync` / `mmtel na-sync` / `mmtel reload` — no restart | portal, or `sqlite3` |
| **Subscriber data** | simservs XML stored in the HSS and fetched over Sh | cached in Redis for `profile-cache-ttl` s; `mmtel flush_cache [impu]` | HSS (in tests: `tests/peer/mmtel_peer.py`) |

A parameter *not* in the first row is a database parameter. The complete
checklist of what must be set to get a first call through is in § 9.

---

## 2. Prerequisites

### 2.1 Host and packages

Reference platform: Ubuntu 22.04 x86-64, ≥ 4 vCPU, ≥ 4 GB RAM, root/sudo.

```bash
sudo apt-get update
# build toolchain + FreeSWITCH headers prerequisites
sudo apt-get install -y build-essential git pkg-config autoconf automake libtool \
     libtool-bin cmake yasm
# mod_diameter (freeDiameter) and mod_mmtel (hiredis, OpenSSL, PCRE, libcurl)
sudo apt-get install -y libfreediameter-dev freediameter-extensions valgrind \
     libhiredis-dev libssl-dev libpcre3-dev libcurl4-openssl-dev
# runtime + tooling
sudo apt-get install -y redis-server redis-tools sqlite3 python3 python3.11 python3.11-venv \
     tcpdump tshark
# portal
sudo apt-get install -y php8.1-cli php8.1-fpm php8.1-sqlite3 php8.1-mbstring php8.1-intl \
     php8.1-curl php8.1-xml php8.1-zip nginx
# Composer: https://getcomposer.org/download/  (install to /usr/local/bin/composer)
```

`mod_mmtel`'s link line is `-lhiredis -lpthread -lcrypto -lpcre -lcurl`
(see `mod_mmtel/Makefile`), so the PCRE and libcurl dev packages are **required**
even though earlier revisions of this document omitted them.

For the regression run (§§ 12–14) you additionally need **SIPp** (`sipp` on `PATH`)
and the Python Diameter test peer:

```bash
# SIPp (3.6+) — build from https://github.com/SIPp/sipp (cmake . && make && sudo make install)
sipp -v | head -1

cd $REPO/mod_diameter/tests/peer && ./setup_venv.sh     # creates ./venv with python-diameter 0.9.0
```

Check that the freeDiameter dictionary extensions exist:

```bash
ls /usr/lib/freeDiameter/dict_nasreq.fdx /usr/lib/freeDiameter/dict_dcca.fdx /usr/lib/freeDiameter/dict_dcca_3gpp.fdx
```

### 2.2 Packet-capture permission (needed for §§ 12–14)

The test sandbox runs entirely on loopback. `tcpdump` needs `CAP_NET_RAW`:

```bash
sudo setcap cap_net_raw,cap_net_admin=eip /usr/bin/tcpdump     # then no sudo is needed
getcap /usr/bin/tcpdump
```

### 2.3 Network peers (production only)

| Peer | Needed for | Detail |
|---|---|---|
| HSS | Sh UDR/PNR (subscriber simservs) | realm + host agreed; route to it from `ConnectPeer` |
| OCS | Ro CCR-I/U/T | realm + host agreed |
| CDF | Rf ACR (optional) | |
| S-CSCF | ISC | iFC pointing at the FreeSWITCH `isc` profile (§ 8.3); its address goes in the `isc` ACL |
| MSC Server | I2 / STN-SR (SRVCC) | its address goes in the `i2-msc` ACL (§ 8.3) |

For a lab with none of these, skip to § 12: the test peer plays HSS+OCS.

---

## 3. Install FreeSWITCH

Skip this section if FreeSWITCH ≥ 1.10 is already installed with its development
headers at `/usr/local/freeswitch` (verify: `PKG_CONFIG_PATH=/usr/local/freeswitch/lib/pkgconfig pkg-config --modversion freeswitch`).
The reference build is `FreeSWITCH 1.10.11-dev (git f1fb052)`.

Build from source (follow the official SignalWire build guide for the full
dependency list; the sequence is):

```bash
git clone https://github.com/signalwire/freeswitch.git -b v1.10.11 /usr/src/freeswitch
cd /usr/src/freeswitch
./bootstrap.sh -j
```

Edit `modules.conf` **before** `./configure` so these modules are built (all
others may stay commented): `mod_console`, `mod_logfile`, `mod_event_socket`,
`mod_commands`, `mod_dptools`, `mod_dialplan_xml`, `mod_sofia`, `mod_conference`,
`mod_loopback`, `mod_sndfile`, `mod_tone_stream`, `mod_h26x`
(announcements/RBT/PRBT, conferencing, video SRVCC and the sandbox use these;
`mod_loopback` is needed only by the test sandbox). Then:

```bash
./configure --prefix=/usr/local/freeswitch
make -j"$(nproc)" && sudo make install
sudo make samples            # only if you want the stock config as a starting point
```

`make install` installs the headers and `lib/pkgconfig/freeswitch.pc` that the
two module Makefiles use. Create an unprivileged service user and give it the tree:

```bash
sudo useradd -r -m -d /var/lib/freeswitch freeswitch || true
sudo chown -R freeswitch:freeswitch /usr/local/freeswitch /var/lib/freeswitch
```

---

## 4. Build and install the modules

`mod_mmtel` depends on `mod_diameter` at *load* time; they build independently.

```bash
cd $REPO/mod_diameter && make && sudo make install     # -> mod_diameter.so
cd $REPO/mod_mmtel    && make && sudo make install     # -> mod_mmtel.so
ls /usr/local/freeswitch/mod | grep -E 'mod_(diameter|mmtel)\.so'
```

If FreeSWITCH is elsewhere: `make PKG_CONFIG_PATH=/opt/freeswitch/lib/pkgconfig`.

Optional C unit tests (CRC16 slotting, number-analysis trie/ranges/plans, identity,
hook plan/breaker, config blob, P-Charging-Vector):

```bash
cd $REPO/mod_mmtel && make test-unit
```

Always build both modules against the **same** FreeSWITCH install the node runs;
after rebuilding a module, restart (or `reload mod_mmtel` / `reload mod_diameter`).

---

## 5. Redis

mod_mmtel stores profile cache, registrations, SCC-AS anchors, dialog counts, CCBS
records, LI warrants and the config last-good copy in Redis.

```bash
sudo systemctl enable --now redis-server
redis-cli ping                               # PONG
```

Single node is the default. For Redis Cluster + DR cluster see § 9.6 (`<ha>`).
In production run Redis on a private interface with `requirepass`/ACL and a
firewall — mod_mmtel's Redis client has no TLS.

---

## 6. Create and import the databases

mod_mmtel reads **two** databases. Schemas and worked samples ship in `mod_mmtel/sql/`:

| File | Content |
|---|---|
| `cfg_schema.sql` | tables `cfg_config`, `cfg_section`, `cfg_param`, `cfg_emergency_number`, `cfg_priority_namespace`, `cfg_roaming_visited`, `cfg_li_endpoint`, `cfg_announcement`, `cfg_wildcard`, `cfg_lnp_map`, `cfg_enum_map`, `cfg_stir_cert`, `cfg_imssf_trigger`, `cfg_hook` |
| `cfg_sample.sql` | a populated example for every section (54 `cfg_param` rows etc.) |
| `na_schema.sql` | `na_plan`, `na_plan_rule`, `na_dn_set`, `na_dn_entry`, `na_dn_entry_attr`, `na_pani_rule`, `na_location_rule`, `na_location_map`, `na_config`, `na_change_log` |
| `na_sample.sql` | two plans (`local`, `global-dn`), nine rules, three DN sets, one PANI rule, two location rules |

Choose **one** of the two routes. Route B (portal-managed) is the production
route; Route A is the quickest for a lab or when you do not need the portal.

### 6.1 Route A — standalone SQLite files (no portal)

```bash
sudo install -d -o freeswitch -g freeswitch /var/lib/freeswitch/db
cd $REPO/mod_mmtel
sudo -u freeswitch sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_schema.sql
sudo -u freeswitch sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_sample.sql
sudo -u freeswitch sqlite3 /var/lib/freeswitch/db/mmtel_na.db  < sql/na_schema.sql
sudo -u freeswitch sqlite3 /var/lib/freeswitch/db/mmtel_na.db  < sql/na_sample.sql
```

The DSNs for § 8.2 are `sqlite:///var/lib/freeswitch/db/mmtel_cfg.db` and
`sqlite:///var/lib/freeswitch/db/mmtel_na.db`. **Edit the sample before going live**
(§ 9): at minimum `scscf-gateway`, `default-domain`, `node-id`, the STIR key/cert
paths, the LI sink directories and the numbering plan.

Migrating a legacy all-XML `mmtel.conf`/number-analysis XML:
`python3 tools/cfg_convert.py <mmtel.conf>` and `python3 tools/na_convert.py <na.xml>`
emit SQL (see [CONFIGURATION.md §2.14](CONFIGURATION.md#214-migrating-from-xml)).

### 6.2 Route B — portal-managed database (recommended)

The portal's migrations create the same `cfg_*`/`na_*` tables (copied from
`sql/` into `mmtel_portal/db/schema/`) **and** its own tables (`user`, RBAC,
`sys_node`, `sys_audit_log`). As shipped, all three portal connections (`db`,
`dbMmtelCfg`, `dbMmtelNa`) point at one SQLite file,
`mmtel_portal/runtime/db/portal.sqlite`; **that same file is what FreeSWITCH
must open** (both DSNs in § 8.2 point at it). Do §7 first, then return here for
the sample import.

**Seeding gotcha (verified).** The portal's migrations already insert
`cfg_config(id=1, revision=0)` and `na_config(id=1, …)`. The sample files also
insert those rows, so importing them over a freshly-migrated database fails with
`UNIQUE constraint failed: cfg_config.id` and the statements after it are not
applied cleanly. Remove the two seed rows first:

```bash
cd $REPO/mmtel_portal
DB=runtime/db/portal.sqlite
sqlite3 $DB "DELETE FROM cfg_config; DELETE FROM na_config;"
sqlite3 $DB < ../mod_mmtel/sql/cfg_sample.sql
sqlite3 $DB < ../mod_mmtel/sql/na_sample.sql
sqlite3 $DB "SELECT * FROM cfg_config; SELECT * FROM na_config; SELECT count(*) FROM cfg_param;"
#            1|1                      1|1|3|2|…                 54
```

Run the import **once** on a fresh database. Re-running it fails on the primary
keys of `cfg_section`/`cfg_param`; to start over, delete `portal.sqlite`, re-run
the migrations and re-import.

Permissions: FreeSWITCH (user `freeswitch`) must be able to **read** the file,
the portal's PHP-FPM user (`www-data`) must be able to **write** it. Use a shared
group:

```bash
sudo groupadd -f mmtel
sudo usermod -aG mmtel freeswitch; sudo usermod -aG mmtel www-data
sudo chgrp -R mmtel $REPO/mmtel_portal/runtime && sudo chmod -R g+rwX $REPO/mmtel_portal/runtime
# every parent directory of the file must be traversable (g+x) by the freeswitch user
```

SQLite allows one writer at a time — fine for a few operators. For many
concurrent editors move the databases to MySQL/PostgreSQL (portal DEPLOYMENT.md
§5.2) and give FreeSWITCH an ODBC DSN (`odbc://dsn:user:pass`); the table
definitions in `cfg_schema.sql`/`na_schema.sql` are SQLite-dialect and must be
adapted by you for another engine.

---

## 7. Install the configuration portal

Full production guidance (HTTPS, hardening, MySQL, backups) is in
[`mmtel_portal/docs/DEPLOYMENT.md`](../../mmtel_portal/docs/DEPLOYMENT.md). The
minimum, tested on the reference box:

```bash
cd $REPO/mmtel_portal
composer install --no-dev --optimize-autoloader          # generates cookieValidationKey
mkdir -p runtime/db
php yii migrate --interactive=0                          # 8 migrations: cfg/na schema + portal tables + seeds
php yii migrate --migrationPath=@yii/rbac/migrations --interactive=0
php yii rbac/init                                        # roles viewer/editor/admin
php yii rbac/seed-admin admin '<a-strong-password>'      # create/reset the admin user
```

Then **before** exposing it: set `YII_DEBUG=false` / `YII_ENV=prod` in
`web/index.php`; replace `params['nodeSecretKey']` (`openssl rand -hex 32`) —
it encrypts the stored ESL passwords; put it behind HTTPS (DEPLOYMENT.md §7–8).

Quick lab run (no nginx):

```bash
php -S 127.0.0.1:8080 -t web
curl -s -o /dev/null -w '%{http_code}\n' 'http://127.0.0.1:8080/index.php?r=site/login'   # 200
```

For nginx + PHP-FPM use the server blocks in DEPLOYMENT.md §8.

### 7.1 What each portal area edits

| Sidebar area | Screens | Database table(s) | Typical use |
|---|---|---|---|
| Core Settings | Sections, Parameters | `cfg_section`, `cfg_param` | every scalar of every section (`scscf-gateway`, timers, STIR, roaming mode, …) and the on/off switch of each section |
| Repeating Lists | Emergency numbers, Priority namespaces, Roaming visited, LI endpoints, Announcements, Wildcards, LNP map, ENUM map, STIR certs, IM-SSF triggers, **Hooks** | `cfg_emergency_number`, `cfg_priority_namespace`, `cfg_roaming_visited`, `cfg_li_endpoint`, `cfg_announcement`, `cfg_wildcard`, `cfg_lnp_map`, `cfg_enum_map`, `cfg_stir_cert`, `cfg_imssf_trigger`, `cfg_hook` | list-shaped config |
| Number Analysis | Plans, Plan rules, DN sets, DN entries (+attrs), PANI rules, Location rules/map, Config, Change log | `na_*` | numbering plan, categories, DN sets, location from P-Access-Network-Info |
| Administration | Nodes, Apply | `sys_node`, `sys_audit_log` | register FreeSWITCH boxes; push `mmtel cfg-sync` (or force `mmtel reload`) |

Each save bumps `cfg_config.revision` / `na_config.revision`; the node's sync
thread notices within `poll-interval` seconds (default 30), or immediately after
**Apply**.

### 7.2 Register the FreeSWITCH node and push configuration

1. Make sure `mod_event_socket` is loaded on the node and listens where the portal can reach it
   (`event_socket.conf.xml`: `listen-ip`, `listen-port` 8021, a non-default `password`).
2. Portal → **Administration → Nodes → New**: Module `MMTel`, Name, Host, ESL Port `8021`, the ESL password.
3. Portal → **Administration → Apply**: tick the node, **Apply (cfg-sync)**.
   Expected result text: `+OK` (the portal ran `mmtel cfg-sync`; "force" runs `mmtel reload`).
   Every apply, success or failure, is written to the audit log.

---

## 8. Configure FreeSWITCH

### 8.1 Load the modules — `autoload_configs/modules.conf.xml`

```xml
<load module="mod_console"/>
<load module="mod_logfile"/>
<load module="mod_event_socket"/>
<load module="mod_commands"/>
<load module="mod_dptools"/>
<load module="mod_dialplan_xml"/>
<load module="mod_sofia"/>
<load module="mod_conference"/>
<load module="mod_sndfile"/>
<load module="mod_tone_stream"/>
<load module="mod_h26x"/>
<load module="mod_diameter"/>      <!-- before mod_mmtel -->
<load module="mod_mmtel"/>
```

Logging: `MM_*` marker lines are NOTICE level. Keep `logfile.conf` mapping
`notice` (and below) enabled — the regression suite and your troubleshooting both
read them. The reference module list is the sandbox
[`tests/fs_sandbox/conf/freeswitch.xml`](../tests/fs_sandbox/conf/freeswitch.xml).

### 8.2 `autoload_configs/mmtel.conf.xml` — bootstrap stub (static)

Start from the sample and edit **only** these (everything else is in the database):

```bash
sudo install -o freeswitch -g freeswitch -D $REPO/mod_mmtel/docs/samples/mmtel.conf.xml \
     /usr/local/freeswitch/conf/autoload_configs/mmtel.conf.xml
```

| Element / param | Set to | Notes |
|---|---|---|
| `<settings> redis-host`, `redis-port` | your Redis | env override: `MMTEL_REDIS_HOST/PORT/TIMEOUT_MS/POOL_SIZE/KEY_PREFIX` |
| `redis-key-prefix` | unique per environment/POP | |
| `redis-timeout-ms` (100), `redis-pool-size` (8) | tune | |
| `<config><db dsn=…>` | **required** — Route A `sqlite:///var/lib/freeswitch/db/mmtel_cfg.db`; Route B `sqlite://$REPO/mmtel_portal/runtime/db/portal.sqlite` (absolute path) | `poll-interval` (30 s), `debounce-ms` (1000), `channel` (`mmtel:invalidate`) |
| `<number-analysis><db dsn=…>` | **required** — Route A `…/mmtel_na.db`; Route B the same portal file | `channel` default `mmtel:na:invalidate` |
| `<ha …>` | optional Redis Cluster + DR, see § 9.6 | place **before** `<settings>`; omit for single Redis |

Without a reachable config DSN the module refuses to start unless Redis still
holds the last-good copy (`mmtel status` then shows `config: source=redis`).

### 8.3 SIP profile and dialplan (ISC from the S-CSCF)

The S-CSCF forwards INVITEs to the AS over ISC according to the subscriber's
iFC. Create a dedicated Sofia profile for it, with a gateway **back** to the
S-CSCF (its name is the value of `scscf-gateway`):

```xml
<!-- autoload_configs/sofia.conf.xml (excerpt) -->
<profile name="isc">
  <settings>
    <param name="sip-ip" value="$${local_ip_v4}"/>
    <param name="sip-port" value="5080"/>
    <param name="rtp-ip" value="$${local_ip_v4}"/>
    <param name="context" value="isc"/>
    <param name="dialplan" value="XML"/>
    <param name="auth-calls" value="false"/>            <!-- trust the S-CSCF by ACL, not by digest -->
    <param name="p-asserted-id-parse" value="verbatim"/>
    <param name="inbound-bypass-media" value="false"/>
    <param name="fire-transfer-events" value="true"/>   <!-- ECT / REFER interception -->
    <param name="inbound-codec-prefs" value="PCMU,PCMA,H264"/>   <!-- H264 only if vSRVCC video is wanted -->
  </settings>
  <gateways>
    <gateway name="scscf">
      <param name="proxy" value="scscf.ims.example:5060"/>
      <param name="register" value="false"/>
    </gateway>
  </gateways>
</profile>
```

**Restrict who may send requests to the AS (required).** mod_mmtel trusts what the S-CSCF puts in the INVITE:
the asserted identity, `P-Access-Network-Info`, priority/emergency indications, the direction and the charging
context. The profile does not authenticate callers (`auth-calls` is `false`), so the **FreeSWITCH ACL is the access
control**. Anything that can reach the SIP port can otherwise impersonate a subscriber, claim emergency/MPS
priority (charging exemptions) or trigger SRVCC handovers. Define one network list per kind of peer, with
`default="deny"`, and apply it to **every** Sofia profile that accepts requests from the network (`isc`, the MSC trunk
`i2-msc`, and any other inbound profile you add):

```xml
<!-- autoload_configs/acl.conf.xml -->
<configuration name="acl.conf" description="Network Lists">
  <network-lists>
    <!-- S-CSCF / IBCF nodes that may send ISC requests to the AS -->
    <list name="scscf_nodes" default="deny">
      <node type="allow" cidr="10.20.0.10/32"/>
      <node type="allow" cidr="10.20.0.11/32"/>
    </list>
    <!-- MSC Servers that may use the I2 / STN-SR trunk -->
    <list name="msc_nodes" default="deny">
      <node type="allow" cidr="10.30.0.5/32"/>
    </list>
  </network-lists>
</configuration>
```

```xml
<!-- in each Sofia profile that accepts requests from the network -->
<profile name="isc">
  <settings>
    <param name="apply-inbound-acl" value="scscf_nodes"/>
    <!-- ... -->
  </settings>
</profile>
<profile name="i2-msc">
  <settings>
    <param name="apply-inbound-acl" value="msc_nodes"/>
    <!-- ... -->
  </settings>
</profile>
```

Requests from any other address are refused with `403 Forbidden` and logged as `Rejected by acl`; they never reach
the dialplan or `mmtel_inbound`. Check the lists from `fs_cli` (`acl <ip> <list>` prints `true`/`false`), then
restart the profile so it picks up `apply-inbound-acl`:

```
fs_cli> reloadacl
fs_cli> acl 10.20.0.10 scscf_nodes     # true  (S-CSCF)
fs_cli> acl 192.0.2.99 scscf_nodes     # false (anything else)
fs_cli> sofia profile isc restart
```

An ACL only checks the source IP: also firewall the SIP ports (5080/5081 in the sandbox), use IPsec/TLS between the
nodes where your core supports it, and keep the profiles on a management/core-facing interface. The ACL does not
cover RTP. The lists belong to the AS side only: they do not restrict calls the AS originates toward the S-CSCF
(`scscf-gateway`).

Dialplan (`dialplan/isc.xml`, context `isc`): every ISC INVITE runs
`mmtel_inbound` with the correct direction. Real S-CSCF deployments distinguish
originating from terminating with the ISC Route (`;orig`) — map that to the
`direction` argument as your Kamailio config provides it. The sandbox uses a
header and the profile name; the relevant extensions are:

```xml
<context name="isc">
  <!-- originating (served user is the caller) -->
  <extension name="orig">
    <condition field="${sip_h_X-MMTel-Dir}" expression="^orig$">
      <action application="mmtel_inbound" data="direction=orig"/>
    </condition>
  </extension>
  <!-- MSC-Server trunk (ICS I2 / Gm): treated as originating, recognised by profile name -->
  <extension name="i2_origination">
    <condition field="${sofia_profile_name}" expression="^i2-msc$">
      <action application="mmtel_inbound" data="direction=orig"/>
    </condition>
  </extension>
  <!-- everything else is terminating (also conf-factory, STN-SR, reverse-STN, E-STN-SR triggers) -->
  <extension name="term">
    <condition field="destination_number" expression="^\+?\d+$|^conf-factory$">
      <action application="set" data="bypass_media=true"/>   <!-- media stays end-to-end -->
      <action application="mmtel_inbound" data="direction=term"/>
    </condition>
  </extension>
</context>
```

`mmtel_inbound` sets `mmtel_*` channel variables, applies every enabled service,
and bridges toward the target (or back through `sofia/gateway/<scscf-gateway>`).
Because `stn-sr` / `reverse-stn` / `e-stn-sr` are matched by the module against the
Request-URI, the dialplan only has to deliver those numbers to `mmtel_inbound`.
Pipeline inputs/outputs: [ARCHITECTURE.md §10](ARCHITECTURE.md#10-interfaces-at-a-glance).

Matching iFC on the S-CSCF (Kamailio `ims_isc` / `scscf.cfg`): an initial-filter
criterion with SIP method `INVITE`, session-case originating and terminating,
application-server URI `sip:<freeswitch-ip>:5080`, default-handling `CONTINUE`
(so a failing AS does not drop calls) — consult your S-CSCF documentation for the
exact syntax.

### 8.4 `autoload_configs/diameter.conf.xml` and the freeDiameter core file (static)

```bash
sudo install -o freeswitch -g freeswitch -D $REPO/mod_mmtel/docs/samples/diameter.conf.xml \
     /usr/local/freeswitch/conf/autoload_configs/diameter.conf.xml
sudo install -d -o freeswitch -g freeswitch /etc/mmtel/diameter
```

In `diameter.conf.xml` set `freediameter-config` to the core file below and
`dest-realm` of each `<application>` (Sh, Ro, optional Rf) to the HSS/OCS realm;
`default-timeout-ms` (5000) bounds each request.

`/etc/mmtel/freeDiameter.conf` (identity/realm are what the HSS/OCS must know):

```conf
Identity = "fs.mmtel.example";
Realm    = "mmtel.example";
Port     = 3868;
SecPort  = 5868;
No_SCTP;
TLS_Cred = "/etc/mmtel/diameter/cert.pem", "/etc/mmtel/diameter/key.pem";
TLS_CA   = "/etc/mmtel/diameter/ca.pem";

LoadExtension = "/usr/lib/freeDiameter/dict_nasreq.fdx";
LoadExtension = "/usr/lib/freeDiameter/dict_dcca.fdx";
LoadExtension = "/usr/lib/freeDiameter/dict_dcca_3gpp.fdx";

ConnectPeer = "hss.mmtel.example" { ConnectTo = "10.0.0.20"; Port = 3868; No_TLS; No_SCTP; };
ConnectPeer = "ocs.mmtel.example" { ConnectTo = "10.0.0.30"; Port = 3868; No_TLS; No_SCTP; };
```

Generate a self-signed TLS pair for lab use with
[`tests/fs_sandbox/gen_certs.sh`](../tests/fs_sandbox/gen_certs.sh); use real
certificates in production. Reference: [CONFIGURATION.md §3](CONFIGURATION.md).

### 8.5 Event socket (for the portal and `fs_cli`)

`autoload_configs/event_socket.conf.xml`: `listen-ip` the address the portal can
reach (use `127.0.0.1` if the portal is on the same host), `listen-port` `8021`,
and a **non-default** `password`. ESL has no TLS — keep it on a trusted network.

### 8.6 Start FreeSWITCH

```bash
sudo -u freeswitch /usr/local/freeswitch/bin/freeswitch -nc
/usr/local/freeswitch/bin/fs_cli -x status                 # ... UP ...
```

(Create a systemd unit for production: `ExecStart=/usr/local/freeswitch/bin/freeswitch -nf -nonat`, `User=freeswitch`, `LimitNOFILE=65536`, `After=redis-server.service`.)

---

## 9. Post-install configuration checklist (what makes it actually work)

Do these in order; each row says **where** the parameter lives.
"Portal" means: Core Settings → Parameters (section/name) or the named list screen.
After editing, **Apply** in the portal (or `fs_cli> mmtel cfg-sync`).

### 9.1 Mandatory for the first call

| # | Parameter | Where | Value / meaning |
|---|---|---|---|
| 1 | Redis host/port/prefix | `mmtel.conf.xml` (static) | reachable Redis |
| 2 | `<config><db dsn>`, `<number-analysis><db dsn>` | `mmtel.conf.xml` (static) | § 8.2 |
| 3 | `settings.scscf-gateway` | portal / `cfg_param` | **required**; name of the Sofia gateway back to the S-CSCF (module will not start without it) |
| 4 | `settings.default-domain` | portal | home domain for bare numbers, e.g. `ims.operator.net` |
| 5 | `settings.node-id` | portal | unique per node (anchor owner pointer) — nodes sharing a DB must each have their own DB or override |
| 6 | Section switches `cfg_section.enabled` | portal → Sections | enable exactly the sections you use (`settings` must be 1); a missing/0 row = section inert |
| 7 | Numbering plan | portal → Number Analysis | at least one `na_plan` (+rules), one `na_dn_set`, and `na_config.global_plan_id`/`default_dn_set_id`; otherwise `mmtel_inbound` hangs up (`no config/number-analysis available`) |
| 8 | Diameter realms/peers | `diameter.conf.xml` + freeDiameter file (static) | § 8.4 |
| 9 | HSS has simservs for your test users | HSS (Sh `User-Data`) | see [HSS_UDA_MMTEL_XML.md](HSS_UDA_MMTEL_XML.md) |
| 10 | `apply-inbound-acl` on every inbound Sofia profile | `sofia.conf.xml` + `acl.conf.xml` (static) | **production: required**; only legitimate S-CSCF / IBCF / MSC nodes may reach the AS (§ 8.3) |
| 11 | `media.prbt-media-dir` and announcement files | portal → Media | a dedicated directory holding only the intended media, owned by the FreeSWITCH user, no symlinks pointing outside it (see [CONFIGURATION.md §2.8](CONFIGURATION.md#28-media--mrfp-media-prbt-announcements-ringback)) |

### 9.2 `settings` section (core behaviour)

| Param | Default | Purpose |
|---|---|---|
| `scscf-gateway` | — required | gateway back to S-CSCF |
| `default-domain` | `ims.test` | domain for bare users |
| `profile-cache-ttl` | 300 s | Sh profile cache lifetime in Redis |
| `max-diversions` | 5 | CDIV loop limit |
| `no-reply-timer` | 20 s | CFNR default |
| `on-hss-failure` | `continue` | `continue` (empty profile) or `reject` |
| `on-ocs-failure` | `terminate` | `terminate` or `continue` |
| `stn-sr` | empty | PS→CS SRVCC trigger R-URI (empty = SRVCC anchoring off) |
| `reverse-stn` | empty | CS→PS reverse-SRVCC trigger R-URI |
| `e-stn-sr` / `eatf` | empty / `false` | emergency SRVCC trigger; honoured only if `eatf=true` |
| `node-id` | `fs-node-1` | unique node identity |
| `anchor-media-mode` | `full` | leave `full` |

### 9.3 Feature sections (database)

Full semantics in [CONFIGURATION.md §2](CONFIGURATION.md#2-mmtelconf--configuration-database-reference).

| Section | Key parameters / lists | Needed for |
|---|---|---|
| `media` | `mode` (`local`/`external`), `prbt-media-dir`, `ringback.tone`; list `cfg_announcement` (ids `barred`, `acr`, `busy`, `unavailable`, `spam`, … → tone_stream or wav) | announcements, RBT, PRBT |
| `conference` | `factory-uri-match`, `room-prefix`, `mode` | ad-hoc CONF |
| `registration` | `reg-default-expires`, `dialog-count-ttl` | registration state, forking, CCBS recall, MWI target |
| `identity` | `resolve.mode`, `lnp.enabled`, `lnp.trigger-*`, `lnp.orig-*`, `enum.*`; lists `cfg_wildcard`, `cfg_lnp_map`, `cfg_enum_map` | LNP/ENUM/wildcard IMPU |
| `emergency` | `service-urn-prefix`, `upstream-marker-var`, `charge`; list `cfg_emergency_number` (max 16) | emergency sessions |
| `priority` | `bypass-barring`, `bypass-charging-deny`; list `cfg_priority_namespace` (max 8) | MPS |
| `roaming` | `mode`, `home-network-id`, `default-policy`; list `cfg_roaming_visited` (max 32; `lbo`/`trf` + route + anchor) | LBO / TRF |
| `lawful-intercept` | `mode`, `iri-sink`, `cc-sink` (writable dirs); list `cfg_li_endpoint` | LI X1/X2/X3 |
| `stir` | `as.enabled/attest/signing-key/x5u`, `vs.enabled/trust-store/iat-freshness`, `spam.*`, `cert-cache-ttl`; list `cfg_stir_cert` | STIR/SHAKEN |
| `im-ssf` | `enabled`, `require-subscription`; list `cfg_imssf_trigger` (`setup`,`answer`,`disconnect`,`ss`) | CAMEL/IN hook |
| `ics` | `ics.msc-server-trunk` (name of the Sofia profile the MSC Server connects to) + section enabled; `settings.cs-gateway` (gateway for CS breakout; empty = T-ADS off) | T-ADS, I2/Gm CS-origination |
| `hook` (`cfg_hook`) | per hook point (`PRE_ROUTING`, `ON_INVITE`, `PRE_ANSWER`, `ON_RESPONSE`, `POST_DIAL`): `enabled`, `driver` (`http`), `url`, `vendor`, `timeout_ms` (50), `connect_timeout_ms` (20), `fail_policy` (`open`/`closed`; `closed` is rejected on `ON_RESPONSE`/`POST_DIAL`), `fail_code` (500), `header_allowlist`, `breaker_threshold` (5), `breaker_cooldown_secs` (30), `max_response_bytes` (65536); `breaker_*`, `pool-size`, `worker-threads` need a restart | external policy handler |

Array caps are hard errors: exceeding a list's cap rejects the whole generation
(the previous config keeps serving).

### 9.4 Number analysis (database `na_*`)

| Table (portal screen) | Purpose |
|---|---|
| `na_plan`, `na_plan_rule` | ordered regex rules; `direction` (0 orig, 1 term, 2 any), `match_mode`, `match_expr`, `replace_tpl`, `category` (`local`, `national`, `international`, `helpline`, …); plans chain through `fallback_plan_id` |
| `na_dn_set`, `na_dn_entry` (+`_attr`) | named DN sets (exact/prefix/range, optional k/v attributes such as `operator`) |
| `na_pani_rule`, `na_location_rule`, `na_location_map` | derive a location token from P-Access-Network-Info and `call-source`, then map to a named location |
| `na_config` | `global_plan_id`, `default_dn_set_id`, `revision` |

Validate any change without a call: `fs_cli> mmtel analyze +911140445050 called call-source=csDelhi`
and `fs_cli> mmtel na-sync`. Bad regexes are rejected at sync with the previous data still serving.

### 9.5 Subscriber profile (HSS side)

Per-user service data is **not** in these databases. The HSS must return the
`simservs` document over Sh for each IMPU; the test peer
[`tests/peer/mmtel_peer.py`](../tests/peer/mmtel_peer.py) is a working catalogue
of examples (CDIV rules, ICB/OCB barring, OIP/OIR, CW, AoC, MWI, SRVCC/TIR/TIP/ECT
flags, PRBT/CAT, CUG, CCBS, MCID, FA group…). The rule: if a feature "does
nothing", first check that the subscriber's simservs enables it
(`MM_PIPE` log line shows what was parsed).

### 9.6 Redis HA / DR (optional, static)

Add an `<ha>` block to `mmtel.conf.xml` (before `<settings>`): `redis-cluster`,
`failover-threshold`, `failback-probe-secs`, `<primary>` and `<dr>` seed nodes.
Restart required. Verify with `mmtel status` (`ha: cluster=on active-dc=primary slot-coverage=16384/16384`)
and `mmtel ha probe`. See [CONFIGURATION.md §2.2](CONFIGURATION.md#22-ha--redis-ha--geo-redundancy-sp12).

### 9.7 STIR key material (if `stir` enabled)

```
as.signing-key : PEM EC P-256 private key         as.x5u      : public URL of the leaf cert
vs.trust-store : directory of STI-CA root PEMs    cfg_stir_cert (x5u → local PEM file)
```
A missing/unloadable signing key silently disables signing (warning logged). A
`vs` with no trust-store trusts only pinned `cfg_stir_cert` entries.

---

## 10. Commissioning checks (run on the live node)

Run each from `fs_cli`. All must pass before the regression run in § 13.

| # | Command | Expect |
|---|---|---|
| 1 | `module_exists mod_diameter` / `module_exists mod_mmtel` | `true` |
| 2 | `mmtel status` | `mod_mmtel: up`, `redis: connected (...)`, `config: source=db scscf-gateway=<yours>`; `source=redis` = config DB was unreachable at boot — fix the DSN/permissions; with HA: `ha: cluster=on active-dc=primary slot-coverage=16384/16384` |
| 3 | `diameter status` | Sh/Ro peers connected |
| 4 | `mmtel analyze +911140445050 called call-source=csDelhi` (use a number from your plan) | right `category`, `dn_set … member=1` |
| 5 | `mmtel register sip:alice@ims.example contact=sip:alice@10.0.0.99 expires=3600`, then `mmtel reg sip:alice@ims.example` | `contacts=1` |
| 6 | `mmtel mwi sip:alice@ims.example messages-waiting=yes voice-new=2` | `+OK mwi` |
| 7 | `mmtel stir sign <orig> <dest>` / `mmtel stir verify <hdr> <dest>` (if STIR) | `ppt=shaken alg=ES256` / `verstat=passed` |
| 8 | `mmtel emerg 112`, `mmtel roam <vplmn>`, `mmtel li list admin`, `mmtel imssf test <impu> dp=setup`, `mmtel ha probe` | per feature |
| 9 | Portal → Apply, node row | `+OK`; audit log row written |
| 10 | One controlled call through the S-CSCF | exactly one `MM_PIPE dir=term … verdict=allow` line per leg, `MM_ROUTE`, charging `MM_CHARGING ccr-i ok` |

Operational one-liners: `mmtel reload` (rebuild now), `mmtel cfg-sync`/`mmtel na-sync`
(only if the revision changed), `mmtel flush_cache [impu]`, `mmtel anchors`
(live SCC-AS anchors).

---
## 11. Verification strategy — what "working" means

Two independent kinds of evidence are collected for every test case:

1. **Assertions** — `run_integration.sh` checks the FreeSWITCH log (`MM_*` markers),
   `fs_cli` command output, the test HSS/OCS log and sipp's exit code, and prints
   `PASS:`/`FAIL:` per assertion.
2. **Packet capture** — `run_with_pcap.sh` records the wire exchange of every
   scenario in its own pcap (SIP, Diameter, policy-hook HTTP, Redis), so you can
   confirm with your own eyes that the right messages left the box.

A case is accepted when its assertions pass **and** the pcap shows the expected
signature given in § 14.

### 11.1 Interfaces and ports in the sandbox (all on `127.0.0.1`)

| Interface | Ports | Peers |
|---|---|---|
| SIP — `isc` profile (served-user ISC ingress) | UDP **5080** | sipp UACs on 5061–5065 → AS |
| SIP — `term` profile (stands in for the S-CSCF **and** the callee) | UDP **5090** | AS → "callee" |
| SIP — `i2-msc` profile (MSC-Server trunk) | UDP **5081** | sipp acting as MSC Server |
| SIP — `reg` profile (REGISTER ingest) | UDP **5075** | sipp (5076) |
| Diameter (Sh + Ro) | TCP **3868** (test HSS/OCS) ⇄ **3869** (FreeSWITCH) | `mmtel_peer.py` |
| Policy-hook HTTP | TCP **8088** | `hook_peer.py` |
| Redis | TCP **6390** (single) / **7000-7002** primary and **7100-7102** DR cluster | |

---

## 12. Prepare the regression sandbox

The sandbox builds its own FreeSWITCH config, SQLite databases and certs under
`/tmp/mm_fs` and starts its own Redis (port 6390), so it does **not** use your
production databases or portal. It does use the FreeSWITCH binaries and the
installed `mod_diameter.so`/`mod_mmtel.so`.

> **Do not run it on a production node.** The suite stops FreeSWITCH between
> scenarios with `fs_cli -x "fsctl shutdown now"` — whichever FreeSWITCH answers
> `fs_cli` on the default ESL port gets shut down — and it kills any process
> named `mmtel_peer.py`/`hook_peer.py`. Run it on a lab host or a dedicated test VM.

Checklist (all must succeed):

```bash
test -x /usr/local/freeswitch/bin/fs_cli && echo fs ok
ls /usr/local/freeswitch/mod/mod_mmtel.so /usr/local/freeswitch/mod/mod_diameter.so
which sipp redis-server sqlite3 tcpdump tshark python3
ls $REPO/mod_diameter/tests/peer/venv/bin/python        # created by setup_venv.sh (§ 2.1)
/usr/bin/getcap /usr/bin/tcpdump                        # cap_net_raw (§ 2.2)
openssl version; ls /usr/lib/freeDiameter/dict_dcca_3gpp.fdx
```

Nothing else needs to be configured: `tests/fs_sandbox/start_fs.sh` generates
certs, converts `na_legacy.xml` into the NA database, loads `sql/cfg_schema.sql` +
`sql/cfg_sample.sql`, applies the sandbox overrides (STIR/LI paths, SRVCC trigger
URIs, ICS trunk, a disabled `PRE_ROUTING` hook row) and execs FreeSWITCH with
`tests/fs_sandbox/conf/`.

### 12.1 Test subscribers (served by `tests/peer/mmtel_peer.py`)

The scripted HSS/OCS answers Sh UDR with a simservs document per IMPU
(`sip:+9111404450NN@ims.test`) and Ro CCR with 2001 + granted units. A few that
recur below (full list in `mmtel_peer.py`):

| Number (`+9111404450…`) | Profile |
|---|---|
| `01` | plain subscriber, call-source `csDelhi` |
| `02` | CDIV **CFU** → `…50` |
| `03` | CDIV **CFB** → `…51` (callee dialplan answers 486) |
| `06` | CDIV **CFNR** → `…52`, 6 s timer (callee never answers) |
| `04` | ICB: rejects anonymous callers and `^\+91120` |
| `05` | OIR + OCB (outgoing international barred) |
| `10` / `11` | AoC / Call Waiting |
| `20` | SCC-AS: `srvcc`, `tir`, `ect` enabled → full-media anchor |
| `21` / `30` / `31` / `32` | TIP / PRBT / network RBT / malicious PRBT code |
| `97` / `99` | MPS (`wps.4`) test line / callee that rings forever |

Test **callee side**: the `callee` dialplan context on port 5090 logs
`MM_CALLEE got=<number> …` (with History-Info, Privacy, P-Charging-Vector) and
answers, answers 486, or rings forever depending on the number.

---

## 13. Run the tests

### 13.1 Without pcaps (quick)

```bash
cd $REPO/mod_mmtel/tests
./run_integration.sh                 # every scenario (≈ 1–1½ h)
./run_integration.sh cdiv charging   # selected scenarios
```

Output is one `PASS:`/`FAIL:` line per assertion and a final
`== N passed, M failed`; exit status is non-zero if anything failed.

### 13.2 With a pcap per scenario (the commissioning run)

[`tests/run_with_pcap.sh`](../tests/run_with_pcap.sh) runs each scenario in its own
`tcpdump` window on `lo` and keeps the pcap, the scenario log and a summary:

```bash
cd $REPO/mod_mmtel/tests
./run_with_pcap.sh -o /srv/mmtel-acceptance/$(date +%F)            # all scenarios
./run_with_pcap.sh -o /tmp/mm_pcap/demo cdiv charging srvcc ect_blind   # a few
```

Result directory:

| File | Content |
|---|---|
| `<scenario>.pcap` | SIP, Diameter, hook HTTP, Redis traffic of that scenario only |
| `<scenario>.log` | the `PASS:`/`FAIL:` lines and `== N passed, M failed` |
| `SUMMARY.txt` | one line per scenario: `PASS`/`FAIL` and packet count |

Capture filter (override with `PCAP_FILTER='…'`):
`(udp portrange 5060-5100) or tcp port 3868 or 3869 or 8088 or 6390 or (tcp portrange 7000-7102)`.

### 13.3 Read a pcap

Text ladder (SIP + Diameter + hook HTTP) with the helper script:

```bash
./pcap_summary.sh /tmp/mm_pcap/demo/cdiv.pcap
```

Sample (scenario `charging`, caller → AS → callee, charged):

```
== SIP (time  src->dst  message  Call-ID[:8]  CSeq)
  14.253  5061->5080  INVITE            1-112044  1 INVITE       <- sipp UAC to the AS (isc)
  14.254  5080->5061  SIP/2.0 100 Trying
  14.263  5080->5090  INVITE            d9a4cc85  …              <- AS egress (new B2BUA leg)
  14.267  5090->5080  SIP/2.0 200 OK
  14.284  5080->5061  SIP/2.0 200 OK    1-112044                 <- answer relayed to caller
  17.798  5080->5090  BYE  /  5080->5061 BYE                      <- teardown of both legs
== Diameter
   9.726  app=0 cmd=257 REQ/ANS rc=2001                           <- CER/CEA (peer up)
  14.256  app=16777217 cmd=306 REQ/ANS rc=2001                    <- Sh UDR/UDA (profile fetch)
  14.259  app=4 cmd=272 REQ cc-type=1 / ANS rc=2001               <- Ro CCR-Initial / answer
  17.799  app=4 cmd=272 REQ cc-type=3 / ANS rc=2001               <- Ro CCR-Terminate
```

Wireshark/tshark by hand — the SIP ports are non-standard, so tell it:

```bash
tshark -r X.pcap -d udp.port==5080,sip -d udp.port==5090,sip -d udp.port==5061,sip \
       -d tcp.port==3868,diameter -d tcp.port==3869,diameter -Y 'sip || diameter'
tshark -r X.pcap -d udp.port==5080,sip -Y 'sip.Method==INVITE' -V | grep -E 'History-Info|Privacy|P-Asserted|Identity:|Resource-Priority|P-Charging'
tshark -r X.pcap -d tcp.port==3868,diameter -d tcp.port==3869,diameter -Y 'diameter.applicationId==4' -T fields -e diameter.CC-Request-Type -e diameter.Result-Code
```

Diameter cheat-sheet: app `16777217` / cmd `306` = Sh UDR/UDA; app `4` / cmd
`272` = Ro CCR/CCA with `CC-Request-Type` 1 = Initial, 2 = Update, 3 = Terminate;
cmd `257` = CER/CEA. `Result-Code 2001` = success, `4012` = credit limit reached.

### 13.4 Pass criteria for the whole run

- `SUMMARY.txt` shows every scenario `PASS`; the grand total of assertions is the
  sum of the per-scenario `== N passed, 0 failed` lines.
- No `SIGSEGV` / `core dumped` in `/tmp/mm_fs/log/freeswitch.log`.
- For each scenario you spot-check (at least one per feature family) the pcap
  matches the signature in § 14.

---

## 14. Test-case catalogue

All **149 scenarios** of `run_integration.sh`, grouped by feature. "Stimulus" is
what the scenario drives; "Pass" is what it asserts; "Pcap" is what the capture
must show. `sipp A→B` means a SIPp UAC dialling number A as caller B toward
the AS. "CLI-only" scenarios have no call: the pcap contains at most Diameter
keep-alive/Redis traffic.

> **Note on the Pcap column.** It states the *expected* wire signature derived from
> the scenario logic and the feature design. It was cross-checked against captures
> only for `load`, `cdiv`, `charging` (and the helper output in § 13.3). If a capture
> differs from the column for another scenario, trust the scenario's assertions
> and treat the column as a review item.

Typical **call signature** referenced below as ⟨call⟩: `INVITE 5061→5080` →
`100` → `INVITE 5080→5090` → `200`/`ACK` → `200` to 5061 → `BYE`; plus
`Sh UDR/UDA` (app 16777217) before the egress INVITE when the profile is not cached,
and Ro `CCR-I` before the egress INVITE / `CCR-T` after `BYE`.

### 14.1 Platform, configuration and redis

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `load` | boot sandbox | `mmtel status` → `mod_mmtel: up` | CER/CEA only |
| `redis` | `mmtel status`, stop Redis, status again | `redis: connected (127.0.0.1:6390)` then `redis: down` | CLI-only |
| `config` | status; set `scscf-gateway=''`, `mmtel reload`; restart with DB unreachable | `config: source=db …`; bad reload `-ERR reload failed`, old config still serving; restart falls back to `source=redis` | CLI-only |
| `reload_live` | `sipp` call running while `mmtel reload` and `na-sync` (plan rule renamed) | `+OK reloaded`, `+OK synced`, in-flight call completes, new rule active, CCR-T for the in-flight call | ⟨call⟩ unbroken across the reload; `CCR-T` after BYE |
| `degraded` | Redis down: two calls; HSS silent | calls complete; **2** Sh UDRs for same IMPU (no cache); `NORMAL_TEMPORARY_FAILURE` on reject policy | two `UDR` in the pcap, none cached |
| `hss_failure` | HSS silent, `on-hss-failure=continue` | `MM_PIPE … found=0` (empty profile) and call proceeds | UDR with no answer |
| `dlg_count` | long call; read dialog counter | counter key exists during call | ⟨call⟩ |

### 14.2 Number analysis, location, plans

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `analyze_dnset` | `mmtel analyze` for exact (100k file), prefix, range, single DN, non-member | `dn_set=delhi member=1` / `member=0`; 100003 entries loaded | CLI-only |
| `location` | `mmtel analyze … pani=3GPP-E-UTRAN-FDD;utran-cell-id-3gpp=…` variants, no PANI, unknown access, other call-source | location `delhi-lte` / `delhi-any` / none per rules | CLI-only |
| `plans` | `analyze` of national, trunk-prefixed, international `00…`, helpline `116xx`, `+1…`, LNP `rn=` URI; break a rule regex, `na-sync`, fix | categories correct; bad regex `-ERR sync failed (bad regex`, old plans still serve; recovery `+OK synced` | CLI-only |

### 14.3 Subscriber profile (Sh) and caching

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `profile` | call to `…02`, again, `flush_cache`, again | UDR carries canonical IMPU; second call **no** new UDR (count 1); after flush count 2 | **exactly 1** UDR for call 1+2, a 2nd after the flush |
| `profile_envelope` | calls to `…80` (Sh-Data/RepositoryData/ServiceData wrapper) and `…81` (`shd:simservs` namespace prefix) | envelope unwrapped, `cfu=1:…` / `cw=1` parsed | UDA with User-Data blob |
| `hold` | profile with HOLD subscription | `MM_HOLD subscribed=1` | ⟨call⟩ |
| `supp_profile` | profile with CW + AoC | `MM_PIPE … cw=1 aoc=1` | UDA |

### 14.4 Communication diversion, barring, OIP/OIR, call waiting

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `services` | dry-run dialplan extensions 9101-9105 (anonymous, pattern, category, OIR) | `verdict=433 anon=1`; pattern barring `603`; `outbar=1 … 603` for international; `oir=1 … allow` | CLI/log-only |
| `routed` | sipp `…01`←`…07` | call completes; `MM_ROUTE target=… category=local`; `MM_CALLEE got=…`; PANI drove location | ⟨call⟩ |
| `sip_services` | OIR call; international call (orig); anonymous → ACR user; Privacy:id → ACR user | OIR: egress `Privacy: id` + anonymised From; barred → **603**; ACR → **433** | egress INVITE has `Privacy: id`, From display `Anonymous`; `SIP/2.0 603` or `433` from 5080→5061, no egress INVITE |
| `cdiv` | CFU (`…02`), CFB (`…03`), CFNR (`…06`) | CFU target `…50` with `History-Info … cause=302`; CFB: first INVITE to `…03` returns **486**, second INVITE to `…51` with `cause=486`; CFNR: ring timeout, **CANCEL** then INVITE to `…52` with `cause=408`; each egress carries `P-Charging-Vector` (`orig-ioi=ims.test`) | two egress INVITEs per call; `486`/`CANCEL`+`487` visible; `History-Info` on the second |
| `cw_busy` | callee busy vs idle with CW | `MM_CW active=1 busy=1` only when genuinely busy; idle: `busy=0` | busy: 486 then call-waiting indication; idle: ⟨call⟩ |
| `cw` | CW-active callee, idle; non-CW busy callee | idle CW callee: busy=0, CFB diversion fires on 486; non-CW: CFB preserved | 486 then diversion INVITE |
| `cfnrc` | register then deregister `…60` (`expires=0`) | `MM_DIVERT cause=404 -> +911140445099` | CLI-driven; diversion INVITE if called |
| `mcid` | calls to `…04`←`…07`, `…05`←private caller | `MM_MCID active=1 caller=<true caller>` even with privacy | ⟨call⟩ (`Privacy` kept to callee) |
| `cat` | CAT subscriber `…05`←`…06` / `…07` | `MM_CAT active=1 tone=ct-vip`; non-matching caller routes normally | ⟨call⟩ |
| `cug` | same-group, mismatched-group, Sh-failed destination | allow=1 ; **603** for mismatch; fail-open on Sh outage | mismatch: `603` and no egress INVITE |

### 14.5 Online charging (Ro), AoC, quota

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `charging` | answered call | `MM_CHARGING ccr-i ok granted=60`; OCS saw CCR-I (`seq=0`) and CCR-T | Ro `CC-Request-Type` 1 → 2001 … 3 → 2001 |
| `ocs_deny` | OCS answers 4012 | caller gets **603**; `MM_CHARGING deny 4012 at ccr-i` | CCR-I answered `Result-Code 4012`; 603 5080→5061; no egress INVITE |
| `quota` | 8 s call, short grant | `CCR-U` at quota expiry; `MM_QUOTA … granted=5 deny=0`; call survives | CCR type 2 mid-call, 2001 |
| `ocs_cutoff` | CCR-U denied | caller receives **BYE**; `MM_QUOTA … deny=1`; hangup cause `ALLOTTED_TIMEOUT` | CCR-U answered 4012 then `BYE` 5080→5061 and →5090 |
| `aoc` | call to `…10`, 9 s | `MM_AOC sub=aoc-s digits=5 exp=-2 cur=826` at answer; `aoc-d` on each CCR-U | CCA carries `Cost-Information`; periodic CCR-U |

### 14.6 Identity: wildcard, LNP, ENUM, STIR/SHAKEN

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `identity_config` | `mmtel status`; break wildcard regex, reload | `resolve: mode=local lnp=1(2) enum=1(1) wildcards=1`; bad regex `-ERR reload failed`, old kept; fixed reload ok | CLI-only |
| `identity_lnp` | `mmtel resolve` of ported/unported/`rn=` URI | rn substituted | CLI-only |
| `identity_lnp_route` | term call to `09876543210` | `MM_RESOLVE lnp e164=+919876543210 rn=+911150042042`, route targets the RN | egress INVITE R-URI contains `rn=` |
| `identity_lnp_orig_config` / `identity_lnp_orig` / `identity_lnp_orig_route` | enable `lnp.orig-enabled` (+`orig-splice-ruri`), reload, `resolve … direction=orig`, orig call | dip fires on originating legs only when enabled; R-URI spliced `;rn=…;npdi` | orig-route: egress R-URI `+919876543210;rn=+911150042042;npdi` |
| `identity_wildcard` | call to in-range `…1190001` vs out-of-range | in-range resolves to `sip:enterprise-acme@ims.test` (`cs=csAcme`); out-of-range empty profile | UDR for the wildcard IMPU |
| `identity_enum` / `identity_enum_route` | `resolve +16502530000`; call to `0016502530000` | `MM_RESOLVE enum … uri=sip:+16502530000@carrier.example`; route uses ENUM target | egress R-URI = carrier URI |
| `identity_seam` | `resolve.mode=external` | `resolve: mode=external`; stub falls back (`not-configured`) | CLI-only |
| `stir_config` | status | `stir: mode=local as=on/A vs=on` | CLI-only |
| `stir_sign` | `mmtel stir sign` | output has `ppt=shaken` and `alg=ES256` | CLI-only |
| `stir_verify` | sign→verify, empty, corrupted signature, wrong `ppt`, TN mismatch | `verstat=passed`; `no-tn-validation`; `reason=bad-sig`; `bad-ppt`; `tn-mismatch` | CLI-only |
| `stir_no_trust_store` | VS without trust anchor | warning `MM_STIR vs … no trust-store`; Redis-cached cert **not** trusted (`reason=no-cert`) | CLI-only |
| `stir_as` | orig call `…01`←`…07` | `MM_STIR sign attest=A` | egress INVITE has an `Identity:` header (`;info=<https://…>;ppt="shaken"`) |
| `stir_vs` | term call without Identity | `MM_STIR verify verstat=no-tn-validation` | ingress INVITE without `Identity` |
| `stir_spam` | caller score ≥ threshold | `MM_STIR spam score=90 action=voicemail` → rerouted to `sip:vm@ims.test`; second caller unaffected | egress INVITE R-URI = voicemail target |
| `stir_spam_emerg` | spam-listed caller dialling 112 | emergency never spam-diverted | ⟨call⟩ to emergency target |

### 14.7 Emergency and MPS

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `emerg_config` | status | `emergency: numbers=3 urn=urn:service:sos charge=off … mps=wps,ets,q735`; `bypass-charging-deny=off` | CLI-only |
| `emerg_classify` | `mmtel emerg` for `urn:service:sos`, `sos.ecall`, `112`, `rp=wps.4`, `rp=foobar.4`, both, ordinary | `class=emergency subtype=sos[.ecall]` / `class=mps ns=wps priority=4` / `class=none`; emergency wins over MPS | CLI-only |
| `emerg_bypass` | barred international call vs emergency vs anonymous emergency vs MPS | control 603; emergency/MPS **bypass** outgoing barring and ACR (`verdict=allow … emerg=sos`) | emergency: egress INVITE present where the control got 603 |
| `emerg_nocharge` | emergency call; MPS call | emergency: `MM_CHARGING skipped: emergency un-charged`, **0** CCRs; MPS: CCR-I and CCR-T | no `app=4` in the emergency pcap; CCR-I/T present in MPS |
| `emerg_egress` | MPS call | `MM_MPS egress rp=wps.4`; status `mps/1` | egress INVITE `Resource-Priority: wps.4` |
| `emerg_rp_inject` | `Resource-Priority: wps.4}evilendpoint` | egress carries only sanitised `wps.4` (no dial-string breakout) | egress `Resource-Priority: wps.4` only |
| `mps_charging_exempt_initial` | OCS silent at CCR-I, MPS call, flag off then on | flag off: call rejected (`CALL_REJECTED`); on: `MM_MPS charging-exempt reason=ccr-i-failed`, call proceeds | unanswered CCR-I; egress INVITE only with flag on |
| `mps_charging_exempt_update` | OCS silent at CCR-U | flag off: BYE at quota; on: `reason=ocs-unreachable`, call survives; non-MPS call still cut | CCR-U unanswered; BYE only for non-MPS |
| `mps_charging_4012_not_bypassed` | explicit 4012 on MPS call | still denied at CCR-I and CCR-U even with flag on | CCA `4012`; 603 / BYE |

### 14.8 Registration, forking, MWI, CCBS, FA

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `reg_ingest` | `mmtel register` (2 contacts, deregister one, GRUU); SIP **REGISTER** to port 5075; unsafe contact with comma | contacts counted 1→2→1; `contacts=[1-9]` after SIP REGISTER; unsafe contact rejected (`MM_REG reject … reason=unsafe`) | REGISTER 5076→5075 and `200 OK` |
| `reg_implicit` | `register … associated=<impu1>,<impu2>` | associated IMPUs share the contact | CLI-only |
| `reg_fork` | two contacts for `…50`, call it | `MM_FORK targets=2` | two parallel egress INVITEs (different R-URIs), one `CANCEL` after the winner answers |
| `fa` | FA group `…101` | `MM_FA targets=2` (group, not the registered contact) | two INVITEs |
| `anchor_fork` | anchor-eligible `…20` with two contacts | `MM_ANCHOR mode=full` and `MM_FORK targets=2` | two INVITEs, media anchored (SDP rewritten to the AS address) |
| `mwi` | `mmtel mwi … messages-waiting=yes voice-new=2`; without IMPU | `+OK mwi`, `MM_MWI … new=2`; missing arg `-ERR mwi failed` | CLI-driven; NOTIFY (`message-summary`) to the target |
| `mwi_contact` | register contact then `mmtel mwi` | `MM_MWI … target=sip:mailbox@10.0.0.5:5060` | NOTIFY toward that contact |
| `ccbs_trigger` | `…20`←`…07` hits busy `…122` | original call reaches callee; `MM_CCBS register caller=… callee=…` | 486 from callee; CCBS record in Redis |
| `ccbs_recall` | register caller, busy call, callee registers | `MM_CCBS recall …`; a-leg recall to caller's contact then callee leg with `P-Charging-Vector` | two new INVITEs after the registration |

### 14.9 SCC-AS anchor, TIP/TIR, ECT, SRVCC family

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `anchor_profile` | call to `…20` | `MM_PIPE … srvcc=1 tir=1 tip=0 ect=1` | UDA |
| `anchor_decision` | `…20` call; non-anchor `…06` call | `MM_ANCHOR mode=full`, `MM_ANCHOR register`; non-anchor takes bypass route | anchor: SDP in egress INVITE points to the AS (media anchored); bypass: caller SDP passed through |
| `tiptir` | `…20`; `…21` | TIR: `200 OK` to caller has `Privacy: id`, `MM_TIR active=1 privacy=id`; TIP `MM_TIP subscribed=1` | `Privacy: id` in the 200 OK |
| `ect_blind` | `…20` in call sends **REFER** (blind) to `…05`; REFER to barred target | `MM_ECT type=blind … rights=1`, `MM_ECT bridged transferor_released=1`, CCR-U on transfer; barred: `MM_ECT reject reason=barred` | `REFER` 5061→5080, `202 Accepted`, new INVITE to target, `NOTIFY` (sipfrag), BYE to transferor; Ro CCR-U |
| `ect_attended` | consultation call + REFER with `Replaces` | `MM_ECT type=attended … rights=1`, `joined=1`; CCR-U | REFER with `Refer-To …?Replaces=`, `202`, bridge |
| `srvcc` | `…20` call anchored; STN-SR INVITE (new INVITE from the MSC, port 5062); STN-SR with no call | `MM_SRVCC swap … old_bye=1`; `srvcc: handovers=N`; CCR-U on handover; unknown: `MM_SRVCC reject reason=no-call` | INVITE to `+99SRVCC`/STN-SR; AS sends re-INVITE/BYE on the PS leg, CCR-U |
| `srvcc_multislot` | two concurrent calls to the same IMPU, hold one | `slot0`,`slot1` in `mmtel anchors`; `MM_ANCHOR hold … held=1` | two dialogs, hold re-INVITE |
| `srvcc_held_single` | single held call then STN-SR | `MM_SRVCC swap … sessions=1` | as `srvcc` |
| `srvcc_multi_handover` | active + waiting call then STN-SR | `sessions=2 … old_bye=2`; `MM_SRVCC held-anchor`; `retrieve`; **2** CCR-U | two PS legs BYE; two CCR-U |
| `srvcc_reverse` | CS→PS reverse trigger `+99RSRVCC` | `MM_SRVCC swap … dir=cs2ps`, `reverse=N` | INVITE to `+99RSRVCC` then leg swap |
| `srvcc_alerting` | callee `…99` rings; STN-SR while alerting | `MM_ANCHOR provisional`, swap executed, `alerting=N`, CCR-U | INVITE→`180` then STN-SR INVITE, `CANCEL`/`BYE` on the PS leg |
| `srvcc_video` | video call (`m=video`) then audio STN-SR | `MM_SRVCC video …` (video detected), swap done, `video=N` | SDP with `m=video` in the initial INVITE |
| `srvcc_emergency` | emergency call then E-STN-SR | `MM_SRVCC eatf …`, `emergency=N`, **no** CCR-U | `Resource-Priority`/emergency marker; no `app=4` update |
| `srvcc_emergency_off` | `eatf=false` live, E-STN-SR | anchor persists, no swap | E-STN-SR INVITE rejected / ignored |
| `atcf_defer` | ATCF-anchored INVITE (`X-ATCF-Anchor: true`) for `…99`, `…20` | `MM_ATCF_DEFER … reason=srvcc-owned-by-atcf` (module defers SRVCC to ATCF); `…20` still full-media anchored | single INVITE with the ATCF marker |
| `tads` | reachable vs unreachable served user (`cs-gateway`) | `MM_TADS … domain=ps reason=reachable`; unreachable → `domain=cs reason=unknown`, `MM_TADS egress gateway=cs-brk` | CS-breakout INVITE with the raw E.164 R-URI |
| `ics_config` | status | `ics: cs-gateway=- … hits=tads-cs/0,tads-ps/0,i2/0` | CLI-only |
| `ics_i2` | call from the MSC trunk (port 5081) for an SRVCC-eligible user | `MM_I2 … trunk=i2-msc`, orig pipeline runs, **not anchored** | INVITE arrives on **5081** |
| `ics_i2_ect` | REFER on an I2 call | `MM_ECT type=blind … i2=1`, CCR-U, no anchor-only media path | INVITE 5081, REFER, CCR-U |
| `ics_i2_conf` | conference-factory call over I2 | `MM_CONF reject reason=i2-no-media` | `SIP 4xx/6xx` to the MSC |

### 14.10 Media: announcements, ringback, PRBT, conference

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `media_config` | `mmtel media test barred` / `prbt:tone_stream://…` / unknown | `exists=1` / `exists=0`; status counters | CLI-only |
| `media_anchor` | PRBT subscriber `…30` | in `mmtel anchors`; `srvcc=0 tir=0 tip=0 ect=0` | media anchored |
| `media_ringback` | `…30` (PRBT), `…31` (network RBT) | `MM_PRBT code=tone_stream://…`; `MM_RBT tone=…` | `183 Session Progress` with SDP (early media) before `200` |
| `media_prbt_inject` | `prbt:http://…`, `prbt:../../etc/passwd`, call to `…32` | `rejected (unsafe)`; `MM_PRBT reject …`; call still completes | normal ⟨call⟩ |
| `media_announce` | barred international; anonymous → ACR | `MM_ANNOUNCE id=barred` / `id=acr` before 603/433 | **early media** (183 + RTP) then `603` / `433` |
| `media_conf` / `conf` | two callers to `conf-factory` | `MM_CONF room=mmtel-adhoc-conf-factory … mode=local`, `conference list` shows the room, CCR-I on join, CCR-T on leave | both INVITEs terminate at the AS (no egress INVITE), RTP from the AS |
| `conf_config` | status | `conference: mode=local … room-prefix=mmtel-adhoc-` | CLI-only |

### 14.11 Roaming, lawful intercept, IM-SSF

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `roam_config` | status | `roaming: mode=local home=… default=home partners=2` | CLI-only |
| `roam_classify` | `mmtel roam <vplmn>` for LBO, TRF, unknown, none, suppress | `policy=lbo … route=sofia/gateway/vplmn-a-brk/ anchor=0`; `trf … anchor=1`; unknown/none/suppress → `home` | CLI-only |
| `roam_pipe` / `roam_route` | call with `P-Visited-Network-ID` of VPLMN-A | `MM_ROAM … policy=lbo`; egress via `vplmn-a-brk` gateway | egress INVITE sent to the breakout gateway |
| `roam_trf` | VPLMN-B | `trf` requests the anchor; status hit counters | media anchored |
| `roam_seam` | `roaming.mode=external` | stub logs `not-configured`, falls through to local table | CLI/log |
| `roam_inert` | section disabled | roaming absent from status; calls home-routed | ⟨call⟩ |
| `li_status`, `li_inert` | status with LI on / section off | `li: mode=local warrants=0 …` / line absent | CLI-only |
| `li_admin` | `mmtel li list` without `admin` | `-ERR admin-gated` | CLI-only |
| `li_x1` | `li add … liid=W1 scope=iri`, `list admin`, `remove` | `+OK warrant added/removed`, list reflects | CLI-only |
| `li_check`, `li_iri` | warranted target calls | `MM_LI iri liid=W1 event=setup` (and answer/release); IRI file in `iri-sink` | ⟨call⟩ **unchanged** (LI is silent on the wire) |
| `li_supp` | warranted CDIV target | `MM_LI iri … event=supp-service:cdiv` | diversion INVITE |
| `li_cc` | `scope=iri+cc` | forced onto the full-media anchor; CC capture file in `cc-sink`; downgrade to `iri` returns to bypass | media anchored only while `cc` warrant active |
| `li_noalert` | add warrant mid-call | call not disturbed; no tell-tale in SIP | no SIP difference before/after |
| `li_failopen` | Redis down | call completes (fail-open) | ⟨call⟩ |
| `li_seam` | `lawful-intercept.mode=external` | `MM_LI x2 mode=external not-configured` | ⟨call⟩ |
| `imssf_status`, `imssf_inert` | status / section off | `imssf: enabled=on armed=setup/1,answer/1,disconnect/1,ss/1 …` / line absent | CLI-only |
| `imssf_test` | `mmtel imssf test <impu> dp=setup` | `would-fire`; `MM_IMSSF dp=setup … detail=test` | CLI-only |
| `imssf_arming` | only `setup` armed | one setup event, no answer/disconnect | ⟨call⟩ |
| `imssf_full` | all DPs armed | setup, answer, disconnect for the served IMPU | ⟨call⟩ |
| `imssf_correlation` | answer DP | carries the Ro CCR-I `Session-Id` | CCR-I `Session-Id` matches the log |
| `imssf_ss` | CFU call | additional `ss` (cdiv) event | diversion INVITE |
| `imssf_subscription` | `require-subscription=true`; `…70` (CAMEL subscriber) vs `…71` | fires only for `…70` (with service-key) | ⟨call⟩ ×2 |

### 14.12 Redis HA / DR (cluster)

These start a 3-node primary Redis Cluster on 7000–7002 (and DR on 7100–7102).

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `cluster_roundtrip` | cluster mode, call | `ha: cluster=on active-dc=primary`, `slot-coverage=16384/16384`, call served | RESP traffic to ports 7000-7002 |
| `cluster_moved` | reshard under traffic | client follows `MOVED`; slot map refreshed | `-MOVED` replies in the Redis pcap, call still completes |
| `cluster_nodedown` | kill one master | still serving | ⟨call⟩ |
| `cluster_single_regression` | cluster off | `ha: cluster=off`; normal call | RESP to 6390 only |
| `cluster_dr_failover` | primary lost | `MM_HA failover redis-dc=dr`; `active-dc=dr` | RESP now to 7100-7102 |
| `cluster_failback` | primary restored, `mmtel ha probe` | `MM_HA failback redis-dc=primary`, once | RESP back to 7000-7002 |
| `cluster_failback_scan` | same warrants on both DCs after failback | `li list admin` → `warrants: 2` (not doubled) | CLI/Redis |
| `cluster_failopen` | both clusters down | call completes (fail-open) | ⟨call⟩ |

### 14.13 External policy hook (HTTP)

Hook points: `ON_INVITE` (before Sh), `PRE_ROUTING`, `PRE_ANSWER`, `ON_RESPONSE`,
`POST_DIAL` (event-bound, asynchronous). The test handler is `tests/peer/hook_peer.py`
(modes: `continue`, plan variants, `hang`).

| Scenario | Stimulus | Pass | Pcap |
|---|---|---|---|
| `hook_disabled_is_inert` | hook off | call completes, no HTTP | **no** TCP/8088 |
| `hook_pre_routing_context` | `PRE_ROUTING` on, CONTINUE plan | request JSON has `hook_point`, `hook_version:1`, `session_uuid` | `POST /hook` to 8088, `200` |
| `hook_applies_mutations` | OIR plan | egress carries `Privacy: id` and the plan's PAI | egress INVITE headers changed |
| `hook_reject` | REJECT plan | caller sees **486** | `486` 5080→5061, no egress INVITE |
| `hook_forward_overrides_cdiv` | FORWARD plan over a CFU user | egress goes to the hook target `…70`, not CFU target; `P-Charging-Vector` kept | egress R-URI = hook target |
| `hook_forward_bypass` | `SET_VARIABLE mmtel_hook_forward` with injection payload | `MM_HOOK forward target failed re-validation`; falls back to the CFU target | egress to `…50` |
| `hook_body_part` | ADD_BODY_PART (`application/pidf+xml`) | `MM_HOOK body-part …`; egress has a multipart body | multipart/mixed INVITE |
| `hook_media_tap` | MODIFY_SDP (media tap) | full-media anchor forced; `MM_HOOK media tap token=taptest sink=…`; file in tap dir; call still reaches callee | media anchored |
| `hook_tap_traversal` | tap token `../..` | `MM_HOOK media tap token=… failed re-validation`; no file outside the sink dir | ⟨call⟩ |
| `hook_malformed_applies_nothing` | CRLF in a plan value | `plan rejected: crlf-in-value`; fail-open call completes | HTTP `200` then ⟨call⟩ |
| `hook_response_size_cap` | oversized reply | treated as failure (`fail-open`), not truncated | long HTTP reply, ⟨call⟩ |
| `hook_fail_closed` | dead URL, `fail_policy=closed`, `fail_code=486` | caller sees **486** (`fail-closed code=486`) | TCP RST on 8088, `486` to caller |
| `hook_fail_closed_rejected_on_event_bound_point` | `closed` on `ON_RESPONSE` | `-ERR reload failed`; point stays `enabled=0` | CLI-only |
| `hook_breaker_trips_and_recovers` | 3 failures → breaker open → cooldown → half-open | `closed -> open`, `breaker-open` short-circuit (no HTTP attempt), `open -> half-open` | HTTP attempts stop while open; resume after cooldown |
| `hook_on_invite_no_userdata` | `ON_INVITE` on | request has **no** `user_data` yet | POST before the Sh UDR |
| `hook_on_invite_reject_skips_hss` | `ON_INVITE` REJECT | 486 and **0** Sh UDR | no `app=16777217` in the pcap |
| `hook_pre_answer_has_userdata` | `PRE_ANSWER` | `user_data` and `"vendor":"PROTOCOLHERMIT"` present | POST after the UDA |
| `hook_multiple_points_ordered` | three points on | call completes; order ON_INVITE → PRE_ROUTING → PRE_ANSWER | three POSTs in order |
| `hook_post_dial_fires` | `POST_DIAL` | worker logs `channel … already gone` (documented sandbox shape); call unaffected | ⟨call⟩ |
| `hook_on_response_fires` | `ON_RESPONSE` on a ringing call | `"hook_point":"ON_RESPONSE"`, `"dialog_state":"early"` | POST after the callee's `180` |
| `hook_async_never_blocks_event_thread` | 3 calls with a 4 s hung handler | all 3 requests reach the peer < 3 s apart | three POSTs ~simultaneously, replies ~4 s later |
| `hook_async_survives_vanished_channel` | 5 rapid hang-ups with `POST_DIAL` | module still up, no crash marker in the log | ⟨call⟩ ×5 |

---

## 15. Reconfiguration without restart

```
fs_cli> mmtel cfg-sync          # reload the config DB if its revision changed
fs_cli> mmtel na-sync           # reload the number-analysis DB if changed
fs_cli> mmtel reload            # unconditional rebuild; +OK reloaded
```
On failure you get `-ERR reload failed (<reason>), kept previous config` (or
`-ERR sync failed …`) — the running generation is untouched. Fix the data and
retry. After an HSS-side profile change: `mmtel flush_cache [impu]`.
Changes to `mmtel.conf.xml` `redis-*`/`<ha>`, to `diameter.conf.xml`/freeDiameter
and to the hook scalars `breaker_threshold`, `breaker_cooldown_secs`, `pool-size`,
`worker-threads` need a FreeSWITCH restart.

---

## 16. Rollback

| Situation | Action |
|-----------|--------|
| Bad config edit | `mmtel reload` already rejected it; correct the row (portal, or `sqlite3`) and reload again. If a *restart* loaded a bad configuration database, the node may have booted from the Redis last-good copy (`config: source=redis`) — fix the database and reload. |
| Bad module build | Reinstall the previous `.so` (keep the prior build), then `reload mod_mmtel` / `reload mod_diameter`, or restart FreeSWITCH. |
| Bad portal change | Portal audit log shows who changed what; restore the SQLite file from backup (`sqlite3 portal.sqlite ".backup /path"` is safe on a live DB), then Apply. |
| Redis/HA incident | `mmtel status` + `mmtel ha probe` to see active-dc; DR failover is automatic per `failover-threshold`. If Redis is fully down, calls fail per `on-hss-failure`/`on-ocs-failure` policy — consider temporarily setting both to `continue`. |
| Emergency stop | Unload with `unload mod_mmtel` (S-CSCF should stop routing to the AS first). |

---

## 17. Troubleshooting

| Symptom | Likely cause | Check / fix |
|---------|--------------|-------------|
| Module won't load, log `config load failed: missing required param scscf-gateway` | `scscf-gateway` unset | Set it as a `cfg_param` row (`section='settings'`) / portal Parameters. |
| `mmtel_inbound` hangs up every call (`no config/number-analysis available`) | `<number-analysis>` DSN missing, or its database has no plan / DN-set / `na_config` | Create at least one plan and DN set; set `na_config.global_plan_id` / `default_dn_set_id`. |
| `config load failed: bad regex …` / `cannot open dn file …` | invalid regex in an `na_plan_rule` / `na_pani_rule` / `cfg_wildcard` row, or unreadable DN file | fix pattern/path; `mmtel reload` |
| `cannot open config dsn '…'` at boot | wrong path, or the `freeswitch` user cannot read the file/dir | check DSN and permissions (§ 6.2 group setup); first boot with no Redis last-good copy cannot proceed |
| `config: source=redis` in `mmtel status` | config DB unreachable at boot; serving last-good cache | fix connectivity, then `mmtel reload` |
| `UNIQUE constraint failed: cfg_config.id` while importing the sample into the portal DB | portal migration already seeded the singleton rows | § 6.2: `DELETE FROM cfg_config; DELETE FROM na_config;` first |
| Portal changes do not reach the node | node reads a *different* DB file than the portal writes; or Apply not run | compare the DSN in `mmtel.conf.xml` with `mmtel_portal/runtime/db/portal.sqlite`; `mmtel status` revision; run Apply |
| Portal Apply: `ESL connect … failed` | node unreachable / `mod_event_socket` not loaded / wrong password / `nodeSecretKey` rotated | § 7.2; re-enter the node's password |
| `redis: down` | wrong host/port, firewall, Redis not running | `redis-cli -h <host> -p <port> ping`; check `MMTEL_REDIS_*` env vs XML |
| Diameter `AVP '<x>' not found in dictionary` | AVP not defined | add a `<define>` in `diameter.conf.xml` or load the right freeDiameter extension |
| Sh/Ro requests time out | peer down / realm mismatch / `default-timeout-ms` too low | `diameter status`, `dest-realm`, `ConnectPeer`; check pcap for CER/CEA |
| A feature "does nothing" | subscriber simservs does not enable it, or its config section is `enabled=0` | `MM_PIPE` log line shows the parsed profile; check `cfg_section` |
| STIR signing silently off | key not loadable | log `as signing-key not loadable`; check PEM (EC P-256) |
| `ha: cluster=… no primary` | `redis-cluster="true"` with empty `<primary>` | add nodes or set cluster false |
| Regression: a scenario hangs / sipp port busy | leftover sipp/FreeSWITCH from an aborted run | `pkill sipp; pkill -f mmtel_peer.py; fs_cli -x 'fsctl shutdown now'`; rerun the scenario |
| Regression: `tcpdump: Operation not permitted` | missing capture capability | § 2.2 |

---

## 18. Escalation

1. Capture: `mmtel status`, `diameter status`, the relevant `MM_PIPE` / `MM_STIR` / `MM_HA` log lines, the loaded `mmtel.conf.xml` / `diameter.conf.xml`, a dump of `cfg_param`/`cfg_section`, and the scenario pcap if reproducible in the sandbox.
2. Config vs. code: a `-ERR` from `mmtel reload` is a config issue (this doc + [CONFIGURATION.md](CONFIGURATION.md)); a crash/leak is a code issue (owning team, with the capture above and a valgrind run via `tests/run_valgrind.sh`).
3. Network-side (peers unreachable, realm/routing) → the HSS/OCS/S-CSCF owners.
