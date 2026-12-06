# Security policy

## Reporting a vulnerability

Please do not open a public issue for security problems. Use GitHub's private
**Security advisories** ("Report a vulnerability") on this repository and include the FreeSWITCH version, a minimal
INVITE or configuration that reproduces the problem and the impact you expect.

## Scope and deployment advice

mod_mmtel acts on SIP signalling, subscriber data from the HSS, answers from an OCS, external HTTP policy hooks,
and a Redis cache. In particular:

- expose the module only to trusted IMS elements, and keep the Diameter and Redis connections on trusted,
  secured networks (Redis should require authentication or be bound to a private interface);
- keep STIR/SHAKEN signing keys, lawful-intercept sinks and the configuration database readable only by the
  FreeSWITCH user, and restrict the hook endpoints you configure;
- review `docs/CONFIGURATION.md` before enabling emergency/MPS charging exemptions or lawful interception.

## Supported versions

Fixes are made on the default branch.
