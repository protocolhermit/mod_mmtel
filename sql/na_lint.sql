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

-- Priority-inversion lint for mod_mmtel number analysis (design §7.1).
--
-- Flags every DN entry that a STRICTLY SHORTER prefix in the same dn-set
-- outranks on priority. That combination is legal -- priority is an override,
-- by design -- but it means the longer, more specific entry can never win, and
-- it is invisible until a call misroutes. Run this on provisioning commit or in
-- CI; an empty result set is the pass condition.
--
-- Portable across SQLite, PostgreSQL and MySQL/MariaDB: substr()/length() only,
-- no concatenation operator, no window functions.
--
--   sqlite3  mmtel_na.db < sql/na_lint.sql
--   psql -d mmtel -f sql/na_lint.sql
--   mysql mmtel < sql/na_lint.sql

SELECT s.name                AS dn_set,
       p.id                  AS masking_entry_id,
       p.pattern             AS masking_prefix,
       p.priority            AS masking_priority,
       e.id                  AS masked_entry_id,
       e.pattern             AS masked_pattern,
       e.priority            AS masked_priority
FROM na_dn_entry p
JOIN na_dn_entry e
  ON  e.dn_set_id = p.dn_set_id
 AND  e.id <> p.id
JOIN na_dn_set s
  ON  s.id = p.dn_set_id
WHERE p.enabled = 1
  AND e.enabled = 1
  AND s.enabled = 1
  AND p.match_type = 2                     -- masking side must be a prefix
  AND e.match_type IN (1, 2)               -- exact or a longer prefix
  AND p.pattern IS NOT NULL
  AND e.pattern IS NOT NULL
  AND length(p.pattern) < length(e.pattern)
  AND substr(e.pattern, 1, length(p.pattern)) = p.pattern
  AND p.priority > e.priority
ORDER BY s.name, p.priority DESC, p.id, e.id;
