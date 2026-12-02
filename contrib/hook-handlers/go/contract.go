// SPDX-License-Identifier: GPL-3.0-or-later
//
// mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
// Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// JSON wire types for the hook contract (design spec 4.1/4.2). Field names
// and shapes are copied verbatim from the spec's JSON examples -- this file
// has no logic, only the shape of the wire.
package main

const HookVersion = 1

type HookRequest struct {
	HookPoint   string      `json:"hook_point"`
	HookVersion int         `json:"hook_version"`
	CallContext CallContext `json:"call_context"`
	UserData    *UserData   `json:"user_data,omitempty"`
}

type CallContext struct {
	SessionUUID  string            `json:"session_uuid"`
	Direction    string            `json:"direction"`
	SIPMethod    string            `json:"sip_method"`
	DialogState  string            `json:"dialog_state"`
	ServedIMPU   string            `json:"served_impu"`
	CallerE164   string            `json:"caller_e164"`
	CalleeE164   string            `json:"callee_e164"`
	CallCategory string            `json:"call_category"`
	NodeID       string            `json:"node_id"`
	TimestampMs  int64             `json:"timestamp_ms"`
	Headers      map[string]string `json:"headers"`
	ChannelVars  map[string]string `json:"channel_vars"`
}

type UserData struct {
	Vendor string `json:"vendor"`
	RawXML string `json:"raw_xml"`
}

// Action is the flattened JSON projection of the proto oneof (spec 4.5): one
// object per action, "type" naming the operation directly. Not every field
// applies to every type -- omitempty keeps the wire output to what a given
// action actually uses.
type Action struct {
	Type   string `json:"type"`
	Name   string `json:"name,omitempty"`
	Value  string `json:"value,omitempty"`
	Key    string `json:"key,omitempty"`
	Code   int    `json:"code,omitempty"`
	Reason string `json:"reason,omitempty"`
}

type ActionPlan struct {
	Actions []Action `json:"actions"`
}

func AddHeader(name, value string) Action {
	return Action{Type: "ADD_HEADER", Name: name, Value: value}
}

func ModifyHeader(name, value string) Action {
	return Action{Type: "MODIFY_HEADER", Name: name, Value: value}
}

func ExportVariable(key, value string) Action {
	return Action{Type: "EXPORT_VARIABLE", Key: key, Value: value}
}
