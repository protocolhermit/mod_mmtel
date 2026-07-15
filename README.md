# mod_mmtel

FreeSWITCH module acting as an IMS MMTel AS (control plane, bypass media):
Huawei-style number analysis (multi DN-set, call-source ⊕ P-Access-Network-Info
location resolution, O(1) lookup at 100k+ DNs), Sh subscriber profiles via
[mod_diameter](../mod_diameter) with Redis caching, supplementary services
(CDIV, OIP/OIR, barring/ACR), and session-based Ro online charging.

Design spec: `docs/superpowers/specs/2026-07-12-mod-mmtel-phase1-design.md`.

## Dependencies

    sudo apt-get install -y libhiredis-dev redis-server sipp
    # plus mod_diameter built and installed (sibling repo)

## Build and Install

    make
    sudo make install     # copies mod_mmtel.so to the FreeSWITCH modules dir

Load in `modules.conf.xml`: `<load module="mod_diameter"/>` then `<load module="mod_mmtel"/>`.

## Configuration

`mmtel.conf` section — served from static XML or mod_xml_curl (identical code
path via `switch_xml_open_cfg`); the resolved XML is cached in Redis
(`mmtel:config:xml`) and used as boot fallback when the source is down.
See `tests/fs_sandbox/conf/freeswitch.xml` for a complete working example of
settings, `<number-analysis>` (location-resolution, local-dn-sets, plans).

`mmtel reload` = build + validate a whole new config generation, atomic swap,
refresh the Redis copy. In-flight calls finish on the generation they started
with. Broken config (bad regex, missing scscf-gateway) is rejected; the running
config keeps serving. Changing redis-* params requires a FreeSWITCH restart.

## API

    mmtel status
    mmtel reload
    mmtel flush_cache [impu]
    mmtel analyze <number> [calling|called] [call-source=<cs>] [pani=<hdr>]

## Dialplan

    <action application="mmtel_inbound" data="direction=orig|term"/>

The app runs profile fetch -> number analysis -> barring/ACR/OIR -> CDIV
originate loop via the `scscf-gateway` -> Ro CCR-I/U/T charging.

## Testing

    tests/run_integration.sh      # full suite (needs redis-server, sipp, peer venv)
    tests/run_valgrind.sh         # leak gate for one routed+charged call

The Diameter test peer reuses mod_diameter's Python venv
(`../mod_diameter/tests/peer/setup_venv.sh` to create it).

The integration suite drives an on-box SIP loopback (sipp → isc profile → `scscf`
gateway → term profile → callee). A UAC `BYE` does not propagate across the on-box
gateway hop, so the charging scenarios end calls with `hupall` (a genuine hangup that
fires `CHANNEL_HANGUP_COMPLETE`). This is a sandbox-loopback artifact, not a product
teardown path: `mm_services_route` sets `hangup_after_bridge=true`, so a real caller
`BYE` on the access leg releases the call normally. Add a two-party (non-loopback)
integration test to cover BYE-driven teardown end to end.

## Operational notes / known limitations

- **`on-ocs-failure=continue` is fail-open by design.** When a CCR-Initial cannot be
  confirmed and the policy is `continue`, the call proceeds *without* an active charging
  session (`mmtel_charging_started` stays unset), so no CCR-Terminate is sent. If the OCS
  actually opened a session for that CCR-I, it is left to the OCS's own timeout to reclaim
  — an accepted operator tradeoff of the fail-open policy. Use `terminate` (default) to
  release calls the OCS cannot authorize.
- **`max-diversions` bounds CFB/CFNR only.** Unconditional forwarding (CFU) is applied once
  before the diversion loop and is not counted against `max-diversions`; `max-diversions=0`
  therefore still honors CFU.
- **Ro charging assumes bypass-media signalling.** CCR-Terminate is driven by the
  `CHANNEL_HANGUP_COMPLETE` event (the signal-bridge leg is torn down before an inline hook
  could run); do not disable the event binding.
- **Changing `redis-*` settings needs a module reload/restart** — `mmtel reload` swaps the
  config generation but keeps the existing Redis connection pool.
- **Full-media anchor is used only for anchor-eligible subscribers.** The anchor pipeline
  (full-media originate via `mm_anchor`) is entered only when a subscriber's simservs
  profile carries at least one of `srvcc_eligible`, `tir_active`, `tip_subscribed`, or
  `ect_allowed`. All other calls continue on the existing `bypass_media` signal-bridge path.
  Profile flags are evaluated per-call from the Sh/Redis cache; no per-subscriber
  configuration is needed on the FreeSWITCH side beyond loading mod_mmtel.
- **SRVCC STN-SR must land on the owning node.** The anchor table is node-local (in-process
  hash). An STN-SR INVITE that arrives at a different cluster node yields a 305 Use-Proxy
  response pointing at the owning node's contact. In a Kamailio cluster, configure
  `dispatcher` or a consistent-hash route so the STN-SR URI resolves to the node that
  anchored the call. Single-node deployments are unaffected. Wrong-node behavior is tested
  via the `MM_SRVCC reject reason=no-call` path only (no cross-node integration test exists).
- **ECT AS-side barring is checked and logged but not enforced at the media plane** in this
  FreeSWITCH version. When `fire-transfer-events=true`, FreeSWITCH executes the REFER
  transfer concurrently with raising the `sofia::transferor` event — the AS cannot own the
  transfer exclusively. Conversely, `disable-transfer=true` prevents the event entirely,
  so the AS cannot observe the REFER at all. The implemented approach fires the barring
  decision to the log (`MM_ECT reject reason=barred`) and relies on the S-CSCF to re-apply
  barring when the transfer INVITE re-traverses it in real IMS. Use `disable-transfer=true`
  on the profile to silence the sofia event and rely wholly on S-CSCF enforcement.

- **Party-change CCR-Updates (SRVCC/ECT) require a pinned Session-Id.** They are emitted on the
  leg that carries `diameter_session_id` (the anchored access leg for ECT; the STN-SR leg after
  the SRVCC context-carry). A CCR-Update with no Session-Id is protocol-invalid and is
  deliberately **not** sent — you will see `MM_CHARGING ccr-u skipped … no-session-id` in the log
  instead. That marker is benign (e.g. a transfer of a call whose CCR-Initial never established a
  session), not an error.
