# Security policy

## Reporting a vulnerability

Please do not open a public issue for security problems. Use GitHub's private
**Security advisories** ("Report a vulnerability") on this repository and include the FreeSWITCH version, a minimal
INVITE or configuration that reproduces the problem and the impact you expect.

## Scope and deployment advice

mod_mmtel acts on SIP signalling, subscriber data from the HSS, answers from an OCS, external HTTP policy hooks,
and a Redis cache. In particular:

- **add a FreeSWITCH ACL**: mod_mmtel does not authenticate SIP callers and trusts the identity, access-network,
  priority and charging data in the INVITE, so apply `apply-inbound-acl` (list with `default="deny"`) to every
  inbound Sofia profile (`isc`, `i2-msc`, ...) allowing only your legitimate S-CSCF / IBCF / MSC nodes, and
  firewall the SIP ports too (see `docs/INSTALLATION.md` §8.3). Without it any host that can reach the port can
  impersonate subscribers, claim emergency/MPS priority or trigger SRVCC;
- keep the Diameter and Redis connections on trusted, secured networks (Redis should require authentication or be
  bound to a private interface);
- keep media directories (`prbt-media-dir`, announcement files) dedicated, owned by the FreeSWITCH user and free of
  symlinks to elsewhere: subscriber-supplied ringback codes are confined to `prbt-media-dir` by name, not by file
  system checks; announcements are trusted configuration; hook-returned media targets are confined to `hook-media-dir` or `tone_stream://` (`docs/CONFIGURATION.md` §2.8);
- keep STIR/SHAKEN signing keys, lawful-intercept sinks and the configuration database readable only by the
  FreeSWITCH user, and restrict the hook endpoints you configure;
- review `docs/CONFIGURATION.md` before enabling emergency/MPS charging exemptions or lawful interception.

## Supported versions

Fixes are made on the default branch.
