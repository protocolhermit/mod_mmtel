/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
 * Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef MM_PROFILE_H
#define MM_PROFILE_H
#include <switch.h>
#include "mm_config.h"

#define MM_BAR_MAX 8
#define MM_TGT 256
#define MM_FA_TGT_MAX 1024   /* ponytail: comma-joined FA target list ceiling — 8 targets × ~120B */

typedef struct {
	int anonymous;      /* ACR: rule matches anonymous callers */
	char match[128];    /* PCRE on peer E.164; "" = unused */
	char category[64];  /* exact category name; "" = unused */
} mm_bar_rule_t;

typedef struct mmtel_session_profile {
	int found;                    /* 0 = empty profile (no services) */
	char call_source[64];
	int oir_active;
	int cfu_active;  char cfu_target[MM_TGT];
	int cfb_active;  char cfb_target[MM_TGT];
	int cfnr_active; char cfnr_target[MM_TGT]; int cfnr_timer;   /* 0 = use settings */
	int cfnrc_active; char cfnrc_target[MM_TGT];   /* CFNRc: not-reachable diversion */
	int in_bar_active;  mm_bar_rule_t in_bar[MM_BAR_MAX];  int in_bar_count;
	int out_bar_active; mm_bar_rule_t out_bar[MM_BAR_MAX]; int out_bar_count;
	int cw_active;                      /* TS 24.615 communication waiting */
	int aoc_active; char aoc_type[16];  /* TS 24.647 advice of charge; type: aoc-s|aoc-d|aoc-e|all */
	int srvcc_eligible;   /* TS 23.237: anchor for SRVCC handover */
	int tir_active;       /* TS 24.608: restrict connected identity on the 200 OK */
	int tip_subscribed;   /* TS 24.608: caller subscribed to see connected identity */
	int ect_allowed;      /* TS 24.629: transferor may invoke ECT */
	int prbt_active; char prbt_code[64];   /* TS 24.647-adjacent: personalized ringback — ponytail: 63-byte ceiling — ample for tone_stream URIs / short media codes; a long URL-style code truncates */
	int network_ringback;                  /* AS-generated network ringback / LBT */
	int roaming_suppressed;   /* SP9: <roaming-allowed active="false"> -> force home-routed */
	int camel_active;              /* SP11: <camel-subscription-info active="true"> present */
	char camel_service_key[32];    /* SP11: opaque service-key, passed through to the sidecar */
	int hold_subscribed;           /* TS 24.610: informational only, no enforcement */
	int fa_active;    char fa_targets[MM_FA_TGT_MAX]; int fa_count;   /* TS 24.604 Annex, comma-list of sip: targets */
	int mcid_active;                                    /* TS 24.616 */
	int cat_active;   mm_bar_rule_t cat_rules[MM_BAR_MAX]; char cat_tones[MM_BAR_MAX][32]; int cat_count;   /* TS 24.182 */
	int cug_active;   char cug_group_id[32]; int cug_outgoing_access;   /* TS 24.654 */
	int ccbs_active;                /* TS 24.6xx: recall on busy */
	int ccnr_active;                /* TS 24.6xx: recall on no-answer */
} mmtel_session_profile_t;

void mm_profile_canonicalize_impu(const char *in, char *out, size_t outlen);
/* Sh profile XML from the last diameter_request on this channel. A spec-compliant
 * HSS sends it as code 702 (decoded name "User-Data-29.329"); the Cx name "User-Data"
 * (606) is kept first for existing peers. NULL/empty if neither is set. */
const char *mm_profile_user_data(switch_channel_t *channel);
switch_status_t mm_profile_parse(const char *xml_str, mmtel_session_profile_t *out);
/* Redis -> Sh UDR -> parse; applies on-hss-failure (channel var
 * mmtel_on_hss_failure overrides per call — test seam). Returns
 * SWITCH_STATUS_FALSE only when policy is "reject" and fetch failed;
 * otherwise fills an empty profile and returns SUCCESS. */
switch_status_t mm_profile_get(switch_core_session_t *session, mm_cfg_gen_t *gen,
							   const char *impu, mmtel_session_profile_t *out);

#endif
