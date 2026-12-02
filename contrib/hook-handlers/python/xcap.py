# SPDX-License-Identifier: GPL-3.0-or-later
#
# mod_mmtel - IMS MMTel / SCC AS module for FreeSWITCH
# Copyright (C) 2026 Protocol Hermit <protocolhermit@gmail.com>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

"""Namespace-aware traversal over the ProtocolHermit HAS9900 SOAP envelope (lxml).

The schema is vendor-controlled and churns without this project's involvement
(design spec 1), so elements are looked up by (namespace, local-name) via
xpath rather than bound into fixed classes -- the same reason mm_profile_parse()
does a tolerant depth-first search for "simservs" instead of a fixed shape
(docs/HSS_UDA_MMTEL_XML.md 1).
"""
from lxml import etree

NS = {
    "soapenv": "http://schemas.xmlsoap.org/soap/envelope/",
    "has": "http://www.protocolhermit.com/HAS",
    "xcap": "http://uri.etsi.org/ngn/params/xml/simservs/xcap",
    "urn": "urn:ietf:params:xml:ns:common-policy",
    "ext": "http://www.protocolhermit.com/IMS/HAS9900/extension",
}


def parse(raw_xml: str):
    """Parses raw_xml verbatim. Raises lxml.etree.XMLSyntaxError on malformed input."""
    return etree.fromstring(raw_xml.encode("utf-8"))


def find(node, path):
    """First xpath match anywhere under node (module NS map), or None."""
    if node is None:
        return None
    if not path.startswith("."):
        path = ".//" + path
    r = node.xpath(path, namespaces=NS)
    return r[0] if r else None


def findall(node, path):
    """All xpath matches under node (module NS map)."""
    if node is None:
        return []
    if not path.startswith("."):
        path = ".//" + path
    return node.xpath(path, namespaces=NS)


def text(node) -> str:
    """Trimmed character content. The ProtocolHermit sample document uses "?" as a
    WSDL-template placeholder for an unset field (spec 7.3) -- treated as
    absent, not as the literal string "?"."""
    if node is None or node.text is None:
        return ""
    v = node.text.strip()
    return "" if v == "?" else v


def attr(node, name: str, default: str = "") -> str:
    if node is None:
        return default
    return node.get(name, default)
