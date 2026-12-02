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

-- mod_mmtel module-configuration schema.
-- Portable across SQLite, PostgreSQL and MySQL/MariaDB: no ENUM, no JSONB,
-- no arrays, no partial indexes. Mirrors sql/na_schema.sql in style.
--
-- Two shapes, because mmtel.conf has two: every <param> and section attribute
-- is a scalar and lives in cfg_param; every repeating child element gets its
-- own table. Redis and database connectivity stay in mmtel.conf and are
-- deliberately absent here -- the module cannot read this database for the
-- credentials it needs to reach this database.

-- Single row (id = 1). Provisioning bumps revision in the same transaction as
-- the data change; the sync thread compares it against the loaded generation.
CREATE TABLE cfg_config (
  id        SMALLINT NOT NULL PRIMARY KEY,   -- always 1
  revision  BIGINT   NOT NULL DEFAULT 0
);

-- Presence of an optional section. Absence cannot be inferred from "no rows in
-- cfg_param", because a section whose values are all defaults legitimately has
-- none. enabled=0 is the same as omitting the XML element: the section is inert.
CREATE TABLE cfg_section (
  section  VARCHAR(32) NOT NULL PRIMARY KEY,
  enabled  SMALLINT    NOT NULL DEFAULT 1
);

-- Scalars. Nested XML scalars are flattened with a dotted name, e.g. the STIR
-- <as enabled="..."/> attribute becomes ('stir', 'as.enabled', 'true').
CREATE TABLE cfg_param (
  section  VARCHAR(32)  NOT NULL,
  name     VARCHAR(64)  NOT NULL,
  value    VARCHAR(256) NOT NULL,
  PRIMARY KEY (section, name)
);

-- ---------------------------------------------------------------------------
-- Repeating elements. seq is load-bearing wherever first-match-wins applies
-- (cfg_roaming_visited, cfg_wildcard): SQL rows have no inherent order, so the
-- loader always reads these with an explicit ORDER BY seq. Without it, routing
-- policy would vary between reloads over identical data.
-- ---------------------------------------------------------------------------

CREATE TABLE cfg_emergency_number (            -- <emergency><number>
  seq     INT         NOT NULL,
  number  VARCHAR(24) NOT NULL
);
CREATE INDEX cfg_emerg_num_ord ON cfg_emergency_number (seq);

CREATE TABLE cfg_priority_namespace (          -- <priority><namespace name=>
  seq   INT         NOT NULL,
  name  VARCHAR(16) NOT NULL
);
CREATE INDEX cfg_prio_ns_ord ON cfg_priority_namespace (seq);

CREATE TABLE cfg_roaming_visited (             -- <roaming><visited>
  seq        INT          NOT NULL,
  match_expr VARCHAR(64)  NOT NULL,
  policy     VARCHAR(8)   NOT NULL,               -- 'home' | 'lbo' | 'trf'
  route      VARCHAR(256) NOT NULL,
  anchor     SMALLINT     NOT NULL DEFAULT 0
);
CREATE INDEX cfg_roam_ord ON cfg_roaming_visited (seq);

CREATE TABLE cfg_li_endpoint (                 -- <lawful-intercept><endpoint>
  seq   INT          NOT NULL,
  name  VARCHAR(64)  NOT NULL,
  x2    VARCHAR(256) NOT NULL,
  x3    VARCHAR(256) NOT NULL
);
CREATE INDEX cfg_li_ep_ord ON cfg_li_endpoint (seq);

CREATE TABLE cfg_announcement (                -- <media><announcements><announce>
  seq   INT          NOT NULL,
  id    VARCHAR(32)  NOT NULL,
  file  VARCHAR(256) NOT NULL
);
CREATE INDEX cfg_announce_ord ON cfg_announcement (seq);

CREATE TABLE cfg_wildcard (                    -- <identity><wildcards><wildcard>
  seq        INT          NOT NULL,
  match_expr VARCHAR(128) NOT NULL,
  impu       VARCHAR(256) NOT NULL
);
CREATE INDEX cfg_wildcard_ord ON cfg_wildcard (seq);

CREATE TABLE cfg_lnp_map (                     -- <identity><resolve><lnp><map>
  seq   INT         NOT NULL,
  e164  VARCHAR(64) NOT NULL,
  rn    VARCHAR(64) NOT NULL
);
CREATE INDEX cfg_lnp_ord ON cfg_lnp_map (seq);

CREATE TABLE cfg_enum_map (                    -- <identity><resolve><enum><map>
  seq   INT          NOT NULL,
  e164  VARCHAR(64)  NOT NULL,
  uri   VARCHAR(256) NOT NULL
);
CREATE INDEX cfg_enum_ord ON cfg_enum_map (seq);

CREATE TABLE cfg_stir_cert (                   -- <stir><vs><cert>
  seq   INT          NOT NULL,
  x5u   VARCHAR(256) NOT NULL,
  file  VARCHAR(256) NOT NULL
);
CREATE INDEX cfg_stir_cert_ord ON cfg_stir_cert (seq);

CREATE TABLE cfg_imssf_trigger (               -- <im-ssf><trigger dp=>
  dp  VARCHAR(16) NOT NULL PRIMARY KEY         -- setup|answer|disconnect|ss
);

-- External policy hook (one row per interception point). Absent or
-- enabled=0 rows leave the feature completely inert.
CREATE TABLE IF NOT EXISTS cfg_hook (
  point                 TEXT PRIMARY KEY,   -- ON_INVITE|PRE_ROUTING|PRE_ANSWER|
                                            -- ON_RESPONSE|POST_DIAL
  enabled               INTEGER NOT NULL DEFAULT 0,
  driver                TEXT    NOT NULL DEFAULT 'http',
  url                   TEXT    NOT NULL DEFAULT '',
  vendor                TEXT    NOT NULL DEFAULT 'STANDARD_3GPP',
  timeout_ms            INTEGER NOT NULL DEFAULT 50,
  connect_timeout_ms    INTEGER NOT NULL DEFAULT 20,
  fail_policy           TEXT    NOT NULL DEFAULT 'open',   -- open|closed
  fail_code             INTEGER NOT NULL DEFAULT 500,
  header_allowlist      TEXT    NOT NULL DEFAULT 'From,To,P-Asserted-Identity,Privacy',
  breaker_threshold     INTEGER NOT NULL DEFAULT 5,
  breaker_cooldown_secs INTEGER NOT NULL DEFAULT 30,
  max_response_bytes    INTEGER NOT NULL DEFAULT 65536
);
