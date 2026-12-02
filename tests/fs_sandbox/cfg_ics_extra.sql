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

-- Sandbox-only: enables ICS I2 recognition for the ics_i2/ics_i2_ect/ics_i2_conf
-- integration scenarios. Separate from sql/cfg_sample.sql, which stays faithful
-- to docs/samples/mmtel-legacy-full.xml (deliberately ICS-less, per Task 10's
-- test_cfg_convert.sh "ics absent from the legacy file" assertion). Mirrors the
-- na_legacy.xml precedent: a sandbox-only fixture layered on the canonical seed.
UPDATE cfg_section SET enabled = 1 WHERE section = 'ics';
INSERT INTO cfg_param (section, name, value) VALUES ('ics', 'msc-server-trunk', 'i2-msc');
