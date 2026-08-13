# mod_mmtel — Installation & Commissioning

**Audience:** operators deploying mod_mmtel (and its dependency mod_diameter)
onto a FreeSWITCH node in an IMS core.

**When to use this runbook:** first-time install, node rebuild, or version
upgrade of mod_mmtel / mod_diameter.

**Related:** parameter reference in [CONFIGURATION.md](CONFIGURATION.md);
design in [ARCHITECTURE.md](ARCHITECTURE.md); sample configs in
[`samples/`](samples/).

---

## 0. Prerequisites & access

| Need | Detail |
|------|--------|
| Host | Linux, FreeSWITCH installed at `/usr/local/freeswitch` (adjust paths if yours differs). |
| Build access | `make`, a C compiler, `pkg-config`, and the FreeSWITCH dev headers (`pkg-config --cflags freeswitch` must work). |
| Root / sudo | To copy `.so` files into the FreeSWITCH modules dir. |
| Redis | Reachable Redis (single node) or a Redis Cluster (+ optional DR cluster) for HA. |
| Diameter peers | Routable HSS (Sh), OCS (Ro), and optionally CDF (Rf); realms/identities agreed. |
| S-CSCF | Kamailio (or equivalent) configured to trigger this AS over ISC via iFC. |
| STIR (optional) | EC P-256 signing key + cert, and a trust-store of STI-CA roots. |

---

## 1. Install dependencies

**mod_diameter** links freeDiameter; **mod_mmtel** links hiredis + OpenSSL.

```bash
# mod_diameter
sudo apt-get install -y libfreediameter-dev freediameter-extensions valgrind
# mod_mmtel
sudo apt-get install -y libhiredis-dev libssl-dev redis-tools
```

Runtime: a Redis server (`redis-server`), and the freeDiameter dictionary
extensions (`dict_dcca`, `dict_dcca_3gpp`, `dict_nasreq`) present under
`/usr/lib/freeDiameter/`.

> Build both modules against the **same** FreeSWITCH install the node runs.
> The Makefiles resolve flags via `PKG_CONFIG_PATH=/usr/local/freeswitch/lib/pkgconfig`.

---

## 2. Build & install the modules

Order matters at *load* time (mmtel depends on diameter), but they build
independently.

```bash
cd mod_diameter
make                       # -> mod_diameter.so   (links -lfdcore -lfdproto)
sudo make install          # copies to $(pkg-config --variable=modulesdir freeswitch)

cd ../mod_mmtel
make                       # -> mod_mmtel.so      (links -lhiredis -lcrypto)
sudo make install
```

Optional unit test (CRC16 slot hashing):

```bash
cd mod_mmtel && make test-unit
```

If your FreeSWITCH lives elsewhere, override the pkg-config path:

```bash
make PKG_CONFIG_PATH=/opt/freeswitch/lib/pkgconfig
```

---

## 3. Load order in FreeSWITCH

In `autoload_configs/modules.conf.xml`, load **mod_diameter before mod_mmtel**,
and after `mod_sofia` / `mod_conference` (mmtel routes to conferences and reads
sofia events):

```xml
<load module="mod_sofia"/>
<load module="mod_conference"/>
<load module="mod_diameter"/>
<load module="mod_mmtel"/>
```

(Reference: the test sandbox load order in
[`../tests/fs_sandbox/conf/freeswitch.xml`](../tests/fs_sandbox/conf/freeswitch.xml).)

---

## 4. Configure freeDiameter (the Diameter stack)

mod_diameter embeds freeDiameter and reads a **separate core config** for
identity/realm/TLS/peers, referenced from `diameter.conf`. Minimal example
(based on [`../tests/fs_sandbox/freeDiameter.conf`](../tests/fs_sandbox/freeDiameter.conf)):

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

---

## 5. Configure the modules

Start from the commented samples and edit for your network:

```bash
sudo install -D docs/samples/diameter.conf.xml /usr/local/freeswitch/conf/autoload_configs/diameter.conf.xml
sudo install -D docs/samples/mmtel.conf.xml    /usr/local/freeswitch/conf/autoload_configs/mmtel.conf.xml
```

Then set the essentials (full reference: [CONFIGURATION.md](CONFIGURATION.md)):

**diameter.conf** — point `freediameter-config` at your core file; set each
`<application dest-realm>` to your HSS/OCS realm.

**mmtel.conf** — at minimum:

| Must set | Why |
|----------|-----|
| `scscf-gateway` | **Required** — sofia gateway back to the S-CSCF; set as a `cfg_param` row, not in `mmtel.conf`. Module refuses to start without it. |
| `node-id` | Unique per node (anchor owner-pointer / HA). |
| `redis-host` / `redis-port` (or `<ha>`) | State store. |
| `default-domain` | Home domain for bare users. |
| `<config><db dsn=.../>` | **Required** — module configuration DSN; module refuses to start without it. |
| `<number-analysis><db dsn=.../>` | Pipeline requires it; `mmtel_inbound` hangs up the call if absent. |

### Database bootstrap

`mmtel.conf`'s `<config>` and `<number-analysis>` DSNs point at databases
this tool does not create for you. Create and seed them before first start
(paths match the sample `mmtel.conf.xml` above; adjust if you edited the DSN):

```sh
sqlite3 /var/lib/freeswitch/db/mmtel_na.db  < sql/na_schema.sql
sqlite3 /var/lib/freeswitch/db/mmtel_na.db  < sql/na_sample.sql
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_schema.sql
sqlite3 /var/lib/freeswitch/db/mmtel_cfg.db < sql/cfg_sample.sql
```

`cfg_sample.sql`/`na_sample.sql` are worked examples, not production data —
replace them with your own provisioning (or migrate a legacy `mmtel.conf` via
[`tools/cfg_convert.py`](../tools/cfg_convert.py), [CONFIGURATION.md §2.14](CONFIGURATION.md#214-migrating-from-xml))
before going live. Without a database at the configured DSN, the module falls
back to the Redis last-good cache if one exists, or refuses to start.

Environment override at boot (systemd unit / start script), if you don't want
Redis coordinates in the XML:

```bash
export MMTEL_REDIS_HOST=10.0.0.10
export MMTEL_REDIS_PORT=6379
export MMTEL_REDIS_KEY_PREFIX=mmtel-pop1
```

### STIR certs (optional)

```
signing-key : PEM EC P-256 private key   (as signing-key="...")
x5u         : public URL of the leaf cert (as x5u="...")
trust-store : directory of STI-CA root PEMs (vs trust-store="...")
```
If the signing key can't be loaded, signing is silently disabled (warning
logged). If `<vs>` is enabled with no trust-store, only pinned `<cert>` entries
are trusted (no chain validation).

### Redis Cluster + DR (optional, HA)

Add an `<ha>` block **before** `<settings>` in `mmtel.conf` — see
[CONFIGURATION.md §2.2](CONFIGURATION.md#22-ha--redis-ha--geo-redundancy-sp12).
Omit it for a single Redis endpoint (the default, byte-identical path).

---

## 6. Wire the S-CSCF / dialplan

The S-CSCF triggers this AS over ISC; on the FreeSWITCH side each leg runs the
`mmtel_inbound` app with the correct direction. Terminating leg example:

```xml
<extension name="mmtel_term">
  <condition field="destination_number" expression="^.*$">
    <action application="set" data="bypass_media=true"/>
    <action application="mmtel_inbound" data="direction=term"/>
    <!-- mmtel sets mmtel_* vars and routes toward scscf-gateway -->
  </condition>
</extension>
```

Originating legs use `direction=orig`. Keep `bypass_media=true` so media stays
end-to-end (the module inserts a media leg only for announcements/conference/
anchor). Pipeline inputs/outputs are the channel variables listed in
[ARCHITECTURE.md §10](ARCHITECTURE.md#10-interfaces-at-a-glance).

---

## 7. Start & commission

Start (or restart) FreeSWITCH, then verify each subsystem from `fs_cli`.

### 7.1 Modules loaded

```
freeswitch@node> module_exists mod_diameter
freeswitch@node> module_exists mod_mmtel
```
Log should show `mmtel: module loaded` and `diameter: loaded N application(s)`.

### 7.2 Core status (config + Redis + HA)

```
freeswitch@node> mmtel status
```
Expect: `mod_mmtel: up`, `redis: connected (...)`, a `config: source=db
scscf-gateway=... ` line, and (if HA) `ha: cluster=on active-dc=primary
slot-coverage=16384/16384 ...`. `source=redis` means the configuration
database was unreachable at boot and the node booted from the last-good
Redis cache — investigate why the `<config><db dsn=>` DSN wasn't reachable.

### 7.3 Diameter reachability

```
freeswitch@node> diameter status
```
Confirm the HSS/OCS peers are connected. Then exercise Sh/Ro end-to-end from a
test extension (see the sandbox dialplan `9001`/`9002` in
[`../tests/fs_sandbox/conf/freeswitch.xml`](../tests/fs_sandbox/conf/freeswitch.xml)).

### 7.4 Number analysis

```
freeswitch@node> mmtel analyze +911140445200 called
freeswitch@node> mmtel analyze 00441632960000 called
```
Check the normalised number, category, and dn-set match your plans.

### 7.5 Registration & MWI

```
freeswitch@node> mmtel register sip:alice@ims.example contact=sip:alice@10.0.0.99 expires=3600
freeswitch@node> mmtel reg sip:alice@ims.example
freeswitch@node> mmtel mwi sip:alice@ims.example messages-waiting=yes voice-new=2
```

### 7.6 STIR (if enabled)

```
freeswitch@node> mmtel stir sign +19995551000 +19995552000
freeswitch@node> mmtel stir verify "<Identity-header-value>" +19995552000
```

### 7.7 Emergency / roaming / LI / IM-SSF spot checks

```
freeswitch@node> mmtel emerg 112
freeswitch@node> mmtel roam visitedplmn-a.example
freeswitch@node> mmtel li ...           # warrant add/list (if lawful-intercept configured)
freeswitch@node> mmtel imssf test sip:alice@ims.example dp=setup
freeswitch@node> mmtel ha probe          # if HA configured
```

### 7.8 First real call

Place a controlled test call through the S-CSCF and confirm a single
`MM_PIPE dir=term ... verdict=allow ...` line per leg in the log, correct
routing, and (where applicable) charging/anchor/announcement behaviour.

### 7.9 Full smoke test (lab only)

The bundled harness stands up Redis + a Diameter peer + a sandbox FreeSWITCH and
runs SIPp scenarios:

```bash
cd mod_mmtel/tests
./run_integration.sh          # all scenarios
```

---

## 8. Reconfiguration (no restart)

```
freeswitch@node> reloadxml
freeswitch@node> mmtel reload        # build-then-swap; +OK reloaded on success
```
On failure you get `-ERR reload failed (<reason>), kept previous config` — the
running config is untouched. Fix and retry. To drop cached subscriber profiles
after an HSS-side change: `mmtel flush_cache [impu]`.

---

## 9. Rollback

| Situation | Action |
|-----------|--------|
| Bad config edit | `mmtel reload` already rejected it; correct the database row (or `mmtel.conf`, for `redis-*`/`<ha>`) and reload again. If a *restart* loaded a bad configuration database, the node may have booted from the Redis last-good copy (`config: source=redis`) — fix the database and reload. |
| Bad module build | Reinstall the previous `.so` (keep the prior build), then `reload mod_mmtel` / `reload mod_diameter`, or restart FreeSWITCH. |
| Redis/HA incident | `mmtel status` + `mmtel ha probe` to see active-dc; DR failover is automatic per `failover-threshold`. If Redis is fully down, calls fail per `on-hss-failure`/`on-ocs-failure` policy — consider temporarily setting both to `continue`. |
| Emergency stop | Unload with `unload mod_mmtel` (S-CSCF should stop routing to the AS first). |

---

## 10. Troubleshooting

| Symptom | Likely cause | Check / fix |
|---------|--------------|-------------|
| Module won't load, log `config load failed: missing required param scscf-gateway` | `scscf-gateway` unset | Set it as a `cfg_param` row (`section='settings'`). |
| `mmtel_inbound` hangs up every call (`no config/number-analysis available`) | `<number-analysis>` DSN missing or its database has no `<plan>` + `<local-dn-sets>` equivalent rows | Add at least one plan and DN-set to the number-analysis database. |
| `config load failed: bad regex ...` / `cannot open dn file ...` | Invalid regex in a `na_plan_rule`/`na_pani_rule`/`cfg_wildcard` row, or an unreadable `<dn file=>` | Fix the pattern / file path; reload. |
| `redis: down` in `mmtel status` | Wrong host/port, firewall, or Redis not running | Verify `redis-cli -h <host> -p <port> ping`; check `MMTEL_REDIS_*` env vs XML. |
| `config: source=redis` after boot | The configuration database was unreachable at startup; the node booted from the Redis last-good cache | Fix DB connectivity/permissions; reload. |
| Diameter `AVP '<x>' not found in dictionary` | AVP not defined | Add a `<define>` in `diameter.conf` or load the right freeDiameter extension. |
| Sh/Ro requests time out | Peer down / realm mismatch / `default-timeout-ms` too low | Check `diameter status`, `dest-realm`, and the freeDiameter `ConnectPeer`. |
| STIR signing silently off | Key not loadable | Log shows `as signing-key not loadable`; check PEM path/format (EC P-256). |
| `ha: cluster=... no primary` warning | `redis-cluster="true"` with empty `<primary>` | Add `<primary><node .../></primary>` or set cluster false. |
| Module refuses to start, `cannot open config dsn` | The `<config><db dsn=>` path is wrong or unreadable by the FreeSWITCH user, and no `<prefix>:config:rows` cache exists yet. | Verify the DSN path/permissions; run the [database bootstrap](#database-bootstrap) if the file was never created. |
| `mmtel status` reports `source=redis` | The config database was unreachable at boot and the node is serving the last-good cache. Changes will not propagate until it returns. | Fix DB connectivity, then `mmtel reload`. |

---

## 11. Escalation

1. Capture: `mmtel status`, `diameter status`, the relevant `MM_PIPE` / `MM_STIR` / `MM_HA` log lines, and the loaded `mmtel.conf` / `diameter.conf`.
2. Config vs. code: a `-ERR` from `mmtel reload` is a config issue (this doc + [CONFIGURATION.md](CONFIGURATION.md)); a crash/leak is a code issue (owning team, with the capture above and a valgrind run via `tests/run_valgrind.sh`).
3. Network-side (peers unreachable, realm/routing) → the HSS/OCS/S-CSCF owners.
