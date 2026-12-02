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

-- Sample mod_mmtel configuration, equivalent to docs/samples/mmtel.conf.xml
-- minus the bootstrap block (redis-*, <ha>, <config>, <number-analysis>),
-- which stays in mmtel.conf.

INSERT INTO cfg_config (id, revision) VALUES (1, 1);

INSERT INTO cfg_section (section, enabled) VALUES
  ('settings', 1), ('media', 1), ('conference', 1), ('registration', 1),
  ('identity', 1), ('emergency', 1), ('priority', 1), ('roaming', 1),
  ('lawful-intercept', 1), ('stir', 1), ('im-ssf', 1), ('ics', 0);

INSERT INTO cfg_param (section, name, value) VALUES
  ('settings', 'scscf-gateway',     'scscf'),
  ('settings', 'profile-cache-ttl', '300'),
  ('settings', 'max-diversions',    '5'),
  ('settings', 'no-reply-timer',    '20'),
  ('settings', 'on-hss-failure',    'continue'),
  ('settings', 'on-ocs-failure',    'terminate'),
  ('settings', 'default-domain',    'ims.test'),
  ('settings', 'stn-sr',            'sip:+99SRVCC@ims.test'),
  ('settings', 'reverse-stn',       'sip:+99RSTN@ims.test'),
  ('settings', 'e-stn-sr',          'sip:+99ESTN@ims.test'),
  ('settings', 'eatf',              'false'),
  ('settings', 'node-id',           'fs-node-1'),
  ('settings', 'anchor-media-mode', 'full'),

  ('media', 'mode',           'local'),
  ('media', 'prbt-media-dir', '/opt/mmtel/prbt'),
  ('media', 'ringback.tone',  'tone_stream://%(2000,4000,440,480)'),

  ('conference', 'factory-uri-match', '^(sip:)?conf-factory@'),
  ('conference', 'room-prefix',       'mmtel-adhoc-'),

  ('registration', 'reg-default-expires', '3600'),
  ('registration', 'dialog-count-ttl',    '14400'),

  ('emergency', 'service-urn-prefix',  'urn:service:sos'),
  ('emergency', 'upstream-marker-var', 'sip_h_P-Emergency'),
  ('emergency', 'charge',              'false'),

  ('priority', 'bypass-barring',       'true'),
  ('priority', 'bypass-charging-deny', 'true'),

  ('roaming', 'mode',            'local'),
  ('roaming', 'home-network-id', 'ims.homeplmn.example'),
  ('roaming', 'default-policy',  'home'),

  ('lawful-intercept', 'mode',      'local'),
  ('lawful-intercept', 'iri-sink',  '/var/lib/mmtel/li/iri'),
  ('lawful-intercept', 'cc-sink',   '/var/lib/mmtel/li/cc'),

  ('identity', 'resolve.mode',             'local'),
  ('identity', 'lnp.enabled',              'true'),
  ('identity', 'lnp.trigger-prefix',       '+91'),
  ('identity', 'enum.enabled',             'true'),
  ('identity', 'enum.trigger-categories',  'international'),
  ('identity', 'lnp.orig-enabled',         'false'),
  ('identity', 'lnp.orig-trigger-prefix',  '+91'),
  ('identity', 'lnp.orig-splice-ruri',     'false'),

  ('stir', 'mode',                 'local'),
  ('stir', 'cert-cache-ttl',       '3600'),
  ('stir', 'as.enabled',           'true'),
  ('stir', 'as.attest',            'A'),
  ('stir', 'as.signing-key',       '/etc/mmtel/stir/leaf.key'),
  ('stir', 'as.x5u',               'https://cert.operator.net/leaf.pem'),
  ('stir', 'vs.enabled',           'true'),
  ('stir', 'vs.trust-store',       '/etc/mmtel/stir/ca_dir'),
  ('stir', 'vs.iat-freshness',     '60'),
  ('stir', 'spam.threshold',       '75'),
  ('stir', 'spam.action',          'voicemail'),
  ('stir', 'spam.target',          'sip:vm@ims.test'),
  ('stir', 'spam.announce-id',     'spam'),

  ('im-ssf', 'enabled',              'true'),
  ('im-ssf', 'require-subscription', 'false');

INSERT INTO cfg_emergency_number (seq, number) VALUES (1, '112'), (2, '911'), (3, '999');

INSERT INTO cfg_priority_namespace (seq, name) VALUES (1, 'wps'), (2, 'ets'), (3, 'q735');

INSERT INTO cfg_roaming_visited (seq, match_expr, policy, route, anchor) VALUES
  (1, 'visitedplmn-a.example', 'lbo', 'sofia/gateway/vplmn-a-brk/', 0),
  (2, 'visitedplmn-b.example', 'trf', 'sofia/gateway/vplmn-b-trf/', 1);

INSERT INTO cfg_li_endpoint (seq, name, x2, x3) VALUES
  (1, 'lig-1', 'sip:x2@lig.secure.example', 'sip:x3@lig.secure.example');

INSERT INTO cfg_announcement (seq, id, file) VALUES
  (1, 'barred',      'tone_stream://%(600,0,480,620);loops=2'),
  (2, 'acr',         'tone_stream://%(600,0,440,480);loops=2'),
  (3, 'busy',        'tone_stream://%(500,500,480,620);loops=2'),
  (4, 'unavailable', 'tone_stream://%(600,0,440);loops=2'),
  (5, 'spam',        '/opt/mmtel/prompts/spam_warning.wav');

INSERT INTO cfg_wildcard (seq, match_expr, impu) VALUES
  (1, '^sip:\+91119\d{4}@', 'sip:enterprise-acme@ims.test');

INSERT INTO cfg_lnp_map (seq, e164, rn) VALUES
  (1, '+919876543210', '+911150042042'),
  (2, '+911140445051', '+911150042099');

INSERT INTO cfg_enum_map (seq, e164, uri) VALUES
  (1, '+16502530000', 'sip:+16502530000@carrier.example;user=phone');

INSERT INTO cfg_stir_cert (seq, x5u, file) VALUES
  (1, 'https://cert.operator.net/leaf.pem', '/etc/mmtel/stir/leaf.pem');

INSERT INTO cfg_imssf_trigger (dp) VALUES ('setup'), ('answer'), ('disconnect'), ('ss');
