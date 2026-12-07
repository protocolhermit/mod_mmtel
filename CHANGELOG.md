# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Security
- Hook `PLAY_MEDIA_THEN_CONTINUE` targets are now confined: `tone_stream://` or a relative path inside the new
  `media.hook-media-dir` setting (default: `prbt-media-dir`), checked after symlink resolution. Other schemes,
  absolute paths and `..` are refused and the call continues without playback.

### Documentation
- Added the requirement to restrict every inbound Sofia profile with a FreeSWITCH ACL (default deny, only legitimate
  S-CSCF / IBCF / MSC nodes): installation guide §8.3, checklist §9.1, README and security policy.
- Documented how each media source is confined (PRBT codes under `prbt-media-dir`, trusted operator announcements,
  confined hook targets) in CONFIGURATION §2.8, FEATURES §3.14, README and the security policy.

## [0.1.0] - 2026-12-06

First tagged release.

### Added
- IMS MMTel / SCC application server module for FreeSWITCH (control plane, bypass media).
- Number analysis: multiple DN-sets, call-source and `P-Access-Network-Info` location resolution,
  O(1) lookup at 100k+ DNs.
- Sh subscriber profiles through [mod_diameter](https://github.com/protocolhermit/mod_diameter) with Redis caching.
- Supplementary services (CDIV, OIP/OIR, barring/ACR) and session-based Ro online charging.
- SRVCC variants (reverse, emergency/EATF, video, alerting-phase).
- Emergency / MPS, identity extras, STIR/SHAKEN, roaming / LBO / RAVEL / TRF, and lawful interception (X1/X2/X3).
- External policy/feature hook engine, configuration database with Redis-cached fallback, HA options.
- Unit tests (`make test-unit`, plus `make test-unit-core` which needs no FreeSWITCH headers), a sipp-based integration suite and a valgrind leak gate.
- GPL-3.0-or-later `LICENSE`, SPDX headers, contributing and security documents.
