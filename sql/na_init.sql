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

-- mod_mmtel number-analysis idempotent provisioning script.
--
-- Creates the schema (if not present) and inserts demo data (if not present).
-- Safe to run multiple times; it never drops or truncates existing tables.
--
-- Usage:
--   sqlite3 /var/lib/mmtel/na.db < sql/na_init.sql
--
-- For PostgreSQL or MySQL/MariaDB substitute the appropriate client.
-- The schema is portable (no ENUM, JSONB, arrays, or partial indexes).

-- ---- schema (CREATE TABLE IF NOT EXISTS) ------------------------------------

CREATE TABLE IF NOT EXISTS na_plan (
  id                BIGINT       NOT NULL PRIMARY KEY,
  name              VARCHAR(64)  NOT NULL UNIQUE,
  fallback_plan_id  BIGINT       NULL,
  enabled           SMALLINT     NOT NULL DEFAULT 1,
  revision          BIGINT       NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS na_plan_rule (
  id           BIGINT       NOT NULL PRIMARY KEY,
  plan_id      BIGINT       NOT NULL,
  direction    SMALLINT     NOT NULL DEFAULT 0,
  match_mode   SMALLINT     NOT NULL DEFAULT 2,
  match_expr   VARCHAR(256) NOT NULL,
  replace_tpl  VARCHAR(256) NULL,
  category     VARCHAR(64)  NULL,
  priority     INT          NOT NULL DEFAULT 0,
  seq          INT          NOT NULL,
  enabled      SMALLINT     NOT NULL DEFAULT 1,
  revision     BIGINT       NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS na_planrule_ord ON na_plan_rule (plan_id, enabled, priority DESC, seq);

CREATE TABLE IF NOT EXISTS na_dn_set (
  id        BIGINT       NOT NULL PRIMARY KEY,
  name      VARCHAR(64)  NOT NULL UNIQUE,
  plan_id   BIGINT       NOT NULL,
  enabled   SMALLINT     NOT NULL DEFAULT 1,
  revision  BIGINT       NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS na_dn_entry (
  id            BIGINT        NOT NULL PRIMARY KEY,
  dn_set_id     BIGINT        NOT NULL,
  match_type    SMALLINT      NOT NULL,
  pattern       VARCHAR(64)   NULL,
  range_start   VARCHAR(24)   NULL,
  range_end     VARCHAR(24)   NULL,
  priority      INT           NOT NULL DEFAULT 0,
  specificity   INT           NOT NULL DEFAULT 0,
  rewrite_mode  SMALLINT      NOT NULL DEFAULT 0,
  rewrite_tpl   VARCHAR(128)  NULL,
  category      VARCHAR(64)   NULL,
  tags          VARCHAR(255)  NULL,
  remarks       VARCHAR(255)  NULL,
  enabled       SMALLINT      NOT NULL DEFAULT 1,
  revision      BIGINT        NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS na_dn_load ON na_dn_entry (dn_set_id, enabled);
CREATE INDEX IF NOT EXISTS na_dn_rev  ON na_dn_entry (revision);

CREATE TABLE IF NOT EXISTS na_dn_entry_attr (
  entry_id  BIGINT       NOT NULL,
  akey      VARCHAR(64)  NOT NULL,
  avalue    VARCHAR(255) NOT NULL,
  PRIMARY KEY (entry_id, akey)
);

CREATE TABLE IF NOT EXISTS na_pani_rule (
  id              BIGINT       NOT NULL PRIMARY KEY,
  name            VARCHAR(64)  NOT NULL UNIQUE,
  access_type_re  VARCHAR(128) NULL,
  param           VARCHAR(64)  NOT NULL,
  match_re        VARCHAR(256) NOT NULL,
  token_tpl       VARCHAR(64)  NOT NULL,
  priority        INT          NOT NULL DEFAULT 0,
  enabled         SMALLINT     NOT NULL DEFAULT 1,
  revision        BIGINT       NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS na_pani_ord ON na_pani_rule (enabled, priority DESC, id);

CREATE TABLE IF NOT EXISTS na_location_rule (
  id              BIGINT       NOT NULL PRIMARY KEY,
  name            VARCHAR(64)  NOT NULL UNIQUE,
  call_source_re  VARCHAR(128) NULL,
  token_re        VARCHAR(128) NULL,
  location        VARCHAR(64)  NOT NULL,
  priority        INT          NOT NULL DEFAULT 0,
  enabled         SMALLINT     NOT NULL DEFAULT 1,
  revision        BIGINT       NOT NULL DEFAULT 0
);
CREATE INDEX IF NOT EXISTS na_locrule_ord ON na_location_rule (enabled, priority DESC, id);

CREATE TABLE IF NOT EXISTS na_location_map (
  id         BIGINT       NOT NULL PRIMARY KEY,
  location   VARCHAR(64)  NOT NULL UNIQUE,
  dn_set_id  BIGINT       NOT NULL,
  revision   BIGINT       NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS na_config (
  id                 SMALLINT   NOT NULL PRIMARY KEY,
  revision           BIGINT     NOT NULL DEFAULT 0,
  default_dn_set_id  BIGINT     NULL,
  global_plan_id     BIGINT     NOT NULL,
  updated_at         TIMESTAMP  NOT NULL
);

CREATE TABLE IF NOT EXISTS na_change_log (
  revision    BIGINT       NOT NULL PRIMARY KEY,
  scope       VARCHAR(16)  NOT NULL,
  scope_key   VARCHAR(64)  NULL,
  changed_at  TIMESTAMP    NOT NULL
);

-- ---- demo data (INSERT OR IGNORE) -------------------------------------------
-- Mirrors na_sample.sql: two numbering plans, three DN-sets (delhi, mumbai,
-- default), location rules for csDelhi, and the singleton na_config row.
-- Running this twice is safe; existing rows are left untouched.

INSERT OR IGNORE INTO na_plan (id, name, fallback_plan_id) VALUES (1, 'local', 2);
INSERT OR IGNORE INTO na_plan (id, name, fallback_plan_id) VALUES (2, 'global-dn', NULL);

INSERT OR IGNORE INTO na_plan_rule (id, plan_id, direction, match_mode, match_expr, replace_tpl, category, seq) VALUES
  (1, 1, 2, 2, '^\+9111\d{8}$',   NULL,     'local',         1),
  (2, 1, 0, 2, '^\+9122\d{8}$',   NULL,     'local',         2),
  (3, 1, 0, 2, '^\+91\d{10}$',    NULL,     'intra-local',   3),
  (4, 1, 1, 2, '^\+\d+$',         NULL,     'local',         4),
  (5, 2, 0, 3, '^00(\d+)$',       '+$1',    'international', 1),
  (6, 2, 0, 3, '^0([1-9]\d{9})$', '+91$1',  'national',      2),
  (7, 2, 2, 2, '^116\d{2}$',      NULL,     'helpline',      3),
  (8, 2, 2, 2, '^\+91\d+$',       NULL,     'national',      4),
  (9, 2, 2, 2, '^\+\d+$',         NULL,     'international', 5);

INSERT OR IGNORE INTO na_dn_set (id, name, plan_id) VALUES
  (1, 'delhi',   1),
  (2, 'mumbai',  1),
  (3, 'default', 1);

INSERT OR IGNORE INTO na_dn_entry (id, dn_set_id, match_type, pattern, range_start, range_end) VALUES
  (1, 1, 2, '+91114044',     NULL, NULL),
  (2, 1, 1, '+911140449999', NULL, NULL),
  (3, 1, 3, NULL, '911140445200', '911140445299'),
  (4, 2, 2, '+91224044',     NULL, NULL),
  (5, 3, 2, '+9111',         NULL, NULL);

INSERT OR IGNORE INTO na_dn_entry_attr (entry_id, akey, avalue) VALUES
  (2, 'operator',     'airtel'),
  (2, 'billing_zone', 'metro');

INSERT OR IGNORE INTO na_pani_rule (id, name, access_type_re, param, match_re, token_tpl) VALUES
  (1, 'eutran-fdd', '^3GPP-E-UTRAN-FDD$', 'utran-cell-id-3gpp', '^(\d{5})', '$1');

INSERT OR IGNORE INTO na_location_rule (id, name, call_source_re, token_re, location, priority) VALUES
  (1, 'delhi-lte', '^csDelhi$', '^40587$', 'delhi-lte', 10),
  (2, 'delhi-any', '^csDelhi$', NULL,      'delhi-any', 0);

INSERT OR IGNORE INTO na_location_map (id, location, dn_set_id) VALUES
  (1, 'delhi-lte', 1),
  (2, 'delhi-any', 1),
  (3, 'csMumbai',  2);

INSERT OR IGNORE INTO na_config (id, revision, default_dn_set_id, global_plan_id, updated_at)
  VALUES (1, 1, 3, 2, CURRENT_TIMESTAMP);

INSERT OR IGNORE INTO na_change_log (revision, scope, scope_key, changed_at)
  VALUES (1, 'all', NULL, CURRENT_TIMESTAMP);
