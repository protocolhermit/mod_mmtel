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

-- mod_mmtel number analysis & routing schema.
-- Portable across SQLite, PostgreSQL and MySQL/MariaDB: no ENUM, no JSONB,
-- no arrays, no partial indexes. Discriminator values are documented inline
-- and mirrored by the MM_NA_* constants in src/mm_na_match.h.

CREATE TABLE na_plan (
  id                BIGINT       NOT NULL PRIMARY KEY,
  name              VARCHAR(64)  NOT NULL UNIQUE,
  fallback_plan_id  BIGINT       NULL,     -- NULL = no fallback (chain ends here)
  enabled           SMALLINT     NOT NULL DEFAULT 1,
  revision          BIGINT       NOT NULL DEFAULT 0
);

CREATE TABLE na_plan_rule (
  id           BIGINT       NOT NULL PRIMARY KEY,
  plan_id      BIGINT       NOT NULL,
  direction    SMALLINT     NOT NULL DEFAULT 0,  -- 0 both, 1 calling, 2 called
  match_mode   SMALLINT     NOT NULL DEFAULT 2,  -- 1 full, 2 regex, 3 regex-substitute
  match_expr   VARCHAR(256) NOT NULL,
  replace_tpl  VARCHAR(256) NULL,                -- required when match_mode = 3
  category     VARCHAR(64)  NULL,
  priority     INT          NOT NULL DEFAULT 0,
  seq          INT          NOT NULL,            -- preserves legacy document order
  enabled      SMALLINT     NOT NULL DEFAULT 1,
  revision     BIGINT       NOT NULL DEFAULT 0
);
CREATE INDEX na_planrule_ord ON na_plan_rule (plan_id, enabled, priority DESC, seq);

CREATE TABLE na_dn_set (
  id        BIGINT       NOT NULL PRIMARY KEY,
  name      VARCHAR(64)  NOT NULL UNIQUE,
  plan_id   BIGINT       NOT NULL,
  enabled   SMALLINT     NOT NULL DEFAULT 1,
  revision  BIGINT       NOT NULL DEFAULT 0
);

CREATE TABLE na_dn_entry (
  id            BIGINT        NOT NULL PRIMARY KEY,
  dn_set_id     BIGINT        NOT NULL,
  match_type    SMALLINT      NOT NULL,   -- 1 exact, 2 prefix, 3 range, 4 regex
  pattern       VARCHAR(64)   NULL,       -- exact | prefix | regex payload
  range_start   VARCHAR(24)   NULL,       -- digits only, no '+'
  range_end     VARCHAR(24)   NULL,
  priority      INT           NOT NULL DEFAULT 0,
  specificity   INT           NOT NULL DEFAULT 0,  -- regex only: supplies match_len
  rewrite_mode  SMALLINT      NOT NULL DEFAULT 0,  -- 0 none, 1 literal, 2 regex-substitute
  rewrite_tpl   VARCHAR(128)  NULL,
  category      VARCHAR(64)   NULL,
  tags          VARCHAR(255)  NULL,       -- injected verbatim
  remarks       VARCHAR(255)  NULL,       -- operator note, never injected
  enabled       SMALLINT      NOT NULL DEFAULT 1,
  revision      BIGINT        NOT NULL DEFAULT 0
);
CREATE INDEX na_dn_load ON na_dn_entry (dn_set_id, enabled);
CREATE INDEX na_dn_rev  ON na_dn_entry (revision);

CREATE TABLE na_dn_entry_attr (
  entry_id  BIGINT       NOT NULL,
  akey      VARCHAR(64)  NOT NULL,
  avalue    VARCHAR(255) NOT NULL,
  PRIMARY KEY (entry_id, akey)
);

CREATE TABLE na_pani_rule (
  id              BIGINT       NOT NULL PRIMARY KEY,
  name            VARCHAR(64)  NOT NULL UNIQUE,
  access_type_re  VARCHAR(128) NULL,        -- NULL = any access type
  param           VARCHAR(64)  NOT NULL,
  match_re        VARCHAR(256) NOT NULL,
  token_tpl       VARCHAR(64)  NOT NULL,
  priority        INT          NOT NULL DEFAULT 0,
  enabled         SMALLINT     NOT NULL DEFAULT 1,
  revision        BIGINT       NOT NULL DEFAULT 0
);
CREATE INDEX na_pani_ord ON na_pani_rule (enabled, priority DESC, id);

CREATE TABLE na_location_rule (
  id              BIGINT       NOT NULL PRIMARY KEY,
  name            VARCHAR(64)  NOT NULL UNIQUE,
  call_source_re  VARCHAR(128) NULL,        -- NULL = any
  token_re        VARCHAR(128) NULL,        -- NULL = any (replaces legacy token="*")
  location        VARCHAR(64)  NOT NULL,
  priority        INT          NOT NULL DEFAULT 0,
  enabled         SMALLINT     NOT NULL DEFAULT 1,
  revision        BIGINT       NOT NULL DEFAULT 0
);
CREATE INDEX na_locrule_ord ON na_location_rule (enabled, priority DESC, id);

CREATE TABLE na_location_map (
  id         BIGINT       NOT NULL PRIMARY KEY,
  location   VARCHAR(64)  NOT NULL UNIQUE,
  dn_set_id  BIGINT       NOT NULL,
  revision   BIGINT       NOT NULL DEFAULT 0
);

-- Singleton. default_dn_set_id and global_plan_id deliberately carry no
-- declared foreign key: they point at tables created later, and a declared FK
-- would make bootstrapping order-dependent for no benefit. The loader
-- validates both at index-build time and fails closed if either dangles.
CREATE TABLE na_config (
  id                 SMALLINT   NOT NULL PRIMARY KEY,   -- always 1
  revision           BIGINT     NOT NULL DEFAULT 0,
  default_dn_set_id  BIGINT     NULL,
  global_plan_id     BIGINT     NOT NULL,
  updated_at         TIMESTAMP  NOT NULL
);

-- One row per logical change. Consumed by Part 2 (live updates); Part 1 only
-- reads na_config.revision, but the table ships now so provisioning can start
-- writing it immediately.
CREATE TABLE na_change_log (
  revision    BIGINT       NOT NULL PRIMARY KEY,
  scope       VARCHAR(16)  NOT NULL,   -- 'dnset' | 'plan' | 'location' | 'all'
  scope_key   VARCHAR(64)  NULL,       -- dn-set or plan name; NULL for global
  changed_at  TIMESTAMP    NOT NULL
);
