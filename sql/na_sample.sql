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

-- The docs/samples/mmtel.conf.xml <number-analysis> block, converted.
-- All priorities are 0, so behaviour is identical to the XML.

INSERT INTO na_plan (id, name, fallback_plan_id) VALUES (1, 'local', 2);
INSERT INTO na_plan (id, name, fallback_plan_id) VALUES (2, 'global-dn', NULL);

INSERT INTO na_plan_rule (id, plan_id, direction, match_mode, match_expr, replace_tpl, category, seq) VALUES
  (1, 1, 2, 2, '^\+9111\d{8}$',   NULL,     'local',       1),
  (2, 1, 0, 2, '^\+9122\d{8}$',   NULL,     'local',       2),
  (3, 1, 0, 2, '^\+91\d{10}$',    NULL,     'intra-local', 3),
  (4, 1, 1, 2, '^\+\d+$',         NULL,     'local',       4),
  (5, 2, 0, 3, '^00(\d+)$',       '+$1',    'international', 1),
  (6, 2, 0, 3, '^0([1-9]\d{9})$', '+91$1',  'national',      2),
  (7, 2, 2, 2, '^116\d{2}$',      NULL,     'helpline',      3),
  (8, 2, 2, 2, '^\+91\d+$',       NULL,     'national',      4),
  (9, 2, 2, 2, '^\+\d+$',         NULL,     'international', 5);

INSERT INTO na_dn_set (id, name, plan_id) VALUES (1, 'delhi', 1), (2, 'mumbai', 1), (3, 'default', 1);

INSERT INTO na_dn_entry (id, dn_set_id, match_type, pattern, range_start, range_end) VALUES
  (1, 1, 2, '+91114044',    NULL, NULL),
  (2, 1, 1, '+911140449999',NULL, NULL),
  (3, 1, 3, NULL, '911140445200', '911140445299'),
  (4, 2, 2, '+91224044',    NULL, NULL),
  (5, 3, 2, '+9111',        NULL, NULL);

INSERT INTO na_pani_rule (id, name, access_type_re, param, match_re, token_tpl) VALUES
  (1, 'eutran-fdd', '^3GPP-E-UTRAN-FDD$', 'utran-cell-id-3gpp', '^(\d{5})', '$1');

-- token="*" becomes a NULL token_re at lower priority, so the specific rule
-- is tried first and the wildcard catches the rest.
INSERT INTO na_location_rule (id, name, call_source_re, token_re, location, priority) VALUES
  (1, 'delhi-lte', '^csDelhi$', '^40587$', 'delhi-lte', 10),
  (2, 'delhi-any', '^csDelhi$', NULL,      'delhi-any', 0);

INSERT INTO na_location_map (id, location, dn_set_id) VALUES
  (1, 'delhi-lte', 1),
  (2, 'delhi-any', 1),
  (3, 'csMumbai',  2);

INSERT INTO na_config (id, revision, default_dn_set_id, global_plan_id, updated_at)
  VALUES (1, 1, 3, 2, '2026-08-11 00:00:00');

-- Metadata on the exact-match Delhi number, so the attr table's shape is
-- exercised by the schema test and by the Task 11 equivalence run.
INSERT INTO na_dn_entry_attr (entry_id, akey, avalue) VALUES
  (2, 'operator', 'airtel'),
  (2, 'billing_zone', 'metro');

-- One change-log row so the table's shape is exercised. Part 1 does not read
-- this table; Part 2's live-update path does.
INSERT INTO na_change_log (revision, scope, scope_key, changed_at) VALUES
  (1, 'all', NULL, '2026-08-11 00:00:00');
