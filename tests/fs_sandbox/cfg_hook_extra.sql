-- Sandbox-only: enables the external policy hook for the scenario_hook_*
-- integration scenarios. Separate from sql/cfg_sample.sql, which stays faithful to
-- docs/samples/mmtel-legacy-full.xml (hooks postdate XML-era config, so the legacy
-- file has no <hook> element and test_cfg_convert.sh diffs cfg_param in full).
-- Mirrors the cfg_ics_extra.sql precedent.
INSERT INTO cfg_section (section, enabled) VALUES ('hook', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('hook', 'pool-size',      '16'),
  ('hook', 'worker-threads', '4'),
  ('hook', 'queue-depth',    '1024');
INSERT INTO cfg_hook (point, enabled, url, vendor, timeout_ms) VALUES
  ('PRE_ROUTING', 0, 'http://127.0.0.1:8088/hook', 'HUAWEI', 50);
