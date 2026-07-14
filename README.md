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
