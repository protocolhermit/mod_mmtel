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

// Package main implements namespace-aware XML parsing for the SOAP-wrapped
// ProtocolHermit HAS9900 MMTelServices payload.
package main

import (
	"encoding/xml"
	"strings"
)

const (
	nsXCAP = "http://uri.etsi.org/ngn/params/xml/simservs/xcap"
	nsURN  = "urn:ietf:params:xml:ns:common-policy"
	nsExt  = "http://www.protocolhermit.com/IMS/HAS9900/extension"
)

// Node is a generic, namespace-aware XML tree. The ProtocolHermit HAS9900 schema is
// vendor-controlled and churns without this project's involvement (spec 1),
// so this parses into a generic tree searched by (namespace, local-name)
// rather than into fixed per-element structs -- the same reason
// mm_profile_parse() does a tolerant depth-first search for "simservs"
// instead of binding to a fixed shape (docs/HSS_UDA_MMTEL_XML.md 1).
type Node struct {
	XMLName xml.Name
	Attrs   []xml.Attr `xml:",any,attr"`
	Content string     `xml:",chardata"`
	Nodes   []Node     `xml:",any"`
}

// ParseEnvelope parses the raw_xml field verbatim -- no assumption about the
// outer SOAP wrapper shape, since Find/FindAll search by namespace+local-name
// anywhere in the tree.
func ParseEnvelope(rawXML string) (*Node, error) {
	var root Node
	if err := xml.Unmarshal([]byte(rawXML), &root); err != nil {
		return nil, err
	}
	return &root, nil
}

// Attr returns the value of the named attribute (namespace-less lookup by
// local name -- "active" and "id" never carry their own namespace in this
// schema), or "" if absent.
func (n *Node) Attr(name string) string {
	if n == nil {
		return ""
	}
	for _, a := range n.Attrs {
		if a.Name.Local == name {
			return a.Value
		}
	}
	return ""
}

// Find returns the first descendant (or n itself) matching (space, local),
// depth-first, or nil if none exists.
func (n *Node) Find(space, local string) *Node {
	if n == nil {
		return nil
	}
	if n.XMLName.Space == space && n.XMLName.Local == local {
		return n
	}
	for i := range n.Nodes {
		if found := n.Nodes[i].Find(space, local); found != nil {
			return found
		}
	}
	return nil
}

// FindAll returns every descendant (and n itself, if it matches) with
// (space, local), depth-first, pre-order.
func (n *Node) FindAll(space, local string) []Node {
	if n == nil {
		return nil
	}
	var out []Node
	if n.XMLName.Space == space && n.XMLName.Local == local {
		out = append(out, *n)
	}
	for i := range n.Nodes {
		out = append(out, n.Nodes[i].FindAll(space, local)...)
	}
	return out
}

// Text returns n's trimmed character content. The ProtocolHermit sample document
// uses "?" as a WSDL-template placeholder for an unset field (spec 7.3) --
// treated as absent, not as the literal string "?".
func Text(n *Node) string {
	if n == nil {
		return ""
	}
	v := strings.TrimSpace(n.Content)
	if v == "?" {
		return ""
	}
	return v
}
