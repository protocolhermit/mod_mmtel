// Package main implements namespace-aware XML parsing for the SOAP-wrapped
// Huawei ATS9900 MMTelServices payload.
package main

import (
	"encoding/xml"
	"strings"
)

const (
	nsXCAP = "http://uri.etsi.org/ngn/params/xml/simservs/xcap"
	nsURN  = "urn:ietf:params:xml:ns:common-policy"
	nsExt  = "http://www.huawei.com/IMS/ATS9900/extension"
)

// Node is a generic, namespace-aware XML tree. The Huawei ATS9900 schema is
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

// Text returns n's trimmed character content. The Huawei sample document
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
