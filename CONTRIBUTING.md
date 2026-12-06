# Contributing

Thanks for helping improve mod_mmtel.

## Getting set up

```bash
make test-unit                    # unit tests; needs only a C compiler and make
make && make install              # needs FreeSWITCH headers, hiredis, libcurl (see README)
tests/run_integration.sh          # full suite: needs redis-server, sipp and the mod_diameter test peer venv
```

## Guidelines

- Keep pure logic (number analysis, identity, CRC, config blob, hook plan, ...) free of FreeSWITCH calls so it
  stays unit-testable under `tests/unit/`.
- Treat SIP headers, Diameter answers, hook responses and configuration rows as untrusted input.
- Add a test with each change, including a negative test for anything that parses input.
- Update `README.md`, `docs/` and `CHANGELOG.md` when behavior changes.
- One logical change per commit, with a conventional prefix (`feat:`, `fix:`, `docs:`, `test:`, `refactor:`, `build:`).
- New files carry the SPDX/GPL header used in `src/`. Contributions are accepted under GPL-3.0-or-later.

## Reporting bugs

Open an issue with the FreeSWITCH version, the relevant `mmtel` configuration (secrets removed) and log lines.
For vulnerabilities see [SECURITY.md](SECURITY.md).
