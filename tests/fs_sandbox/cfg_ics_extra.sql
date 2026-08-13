-- Sandbox-only: enables ICS I2 recognition for the ics_i2/ics_i2_ect/ics_i2_conf
-- integration scenarios. Separate from sql/cfg_sample.sql, which stays faithful
-- to docs/samples/mmtel-legacy-full.xml (deliberately ICS-less, per Task 10's
-- test_cfg_convert.sh "ics absent from the legacy file" assertion). Mirrors the
-- na_legacy.xml precedent: a sandbox-only fixture layered on the canonical seed.
UPDATE cfg_section SET enabled = 1 WHERE section = 'ics';
INSERT INTO cfg_param (section, name, value) VALUES ('ics', 'msc-server-trunk', 'i2-msc');
