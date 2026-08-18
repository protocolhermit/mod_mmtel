-- Sandbox-only: enables the external policy hook for the scenario_hook_*
-- integration scenarios. Separate from sql/cfg_sample.sql, which stays faithful to
-- docs/samples/mmtel-legacy-full.xml (hooks postdate XML-era config, so the legacy
-- file has no <hook> element and test_cfg_convert.sh diffs cfg_param in full).
-- Mirrors the cfg_ics_extra.sql precedent.
INSERT INTO cfg_section (section, enabled) VALUES ('hook', 1);
INSERT INTO cfg_param (section, name, value) VALUES
  ('hook', 'pool-size',      '16'),
  ('hook', 'worker-threads', '4'),
  ('hook', 'queue-depth',    '1024'),
  -- MODIFY_SDP tap sink for scenario_hook_media_tap. Mirrors the
  -- lawful-intercept cc-sink layout under /tmp/mm_fs so the scenario can assert
  -- on a real artifact appearing on disk.
  ('hook', 'media-sink-dir', '/tmp/mm_fs/hook/tap');
-- breaker_threshold/breaker_cooldown_secs deliberately differ from the schema's hardcoded
-- fallback (5/30, see cfg_schema.sql) so scenario_hook_breaker_trips_and_recovers can prove
-- mm_hook_init() actually seeds the breaker from this row instead of the fallback.
INSERT INTO cfg_hook (point, enabled, url, vendor, timeout_ms, breaker_threshold, breaker_cooldown_secs) VALUES
  ('PRE_ROUTING', 0, 'http://127.0.0.1:8088/hook', 'HUAWEI', 50, 3, 3);
