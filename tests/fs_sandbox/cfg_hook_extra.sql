-- SPDX-License-Identifier: GPL-3.0-or-later
--
-- mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
-- Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
--
-- This program is free software: you can redistribute it and/or modify
-- it under the terms of the GNU General Public License as published by
-- the Free Software Foundation, either version 3 of the License, or
-- (at your option) any later version.
--
-- This program is distributed in the hope that it will be useful,
-- but WITHOUT ANY WARRANTY; without even the implied warranty of
-- MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
-- GNU General Public License for more details.
--
-- You should have received a copy of the GNU General Public License
-- along with this program.  If not, see <https://www.gnu.org/licenses/>.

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
  ('PRE_ROUTING', 0, 'http://127.0.0.1:8088/hook', 'PROTOCOLHERMIT', 50, 3, 3);
