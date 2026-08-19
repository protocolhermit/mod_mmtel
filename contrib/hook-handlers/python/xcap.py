"""Namespace-aware traversal over the Huawei ATS9900 SOAP envelope (lxml).

The schema is vendor-controlled and churns without this project's involvement
(design spec 1), so elements are looked up by (namespace, local-name) via
xpath rather than bound into fixed classes -- the same reason mm_profile_parse()
does a tolerant depth-first search for "simservs" instead of a fixed shape
(docs/HSS_UDA_MMTEL_XML.md 1).
"""
from lxml import etree

NS = {
    "soapenv": "http://schemas.xmlsoap.org/soap/envelope/",
    "ats": "http://www.huawei.com/ATS",
    "xcap": "http://uri.etsi.org/ngn/params/xml/simservs/xcap",
    "urn": "urn:ietf:params:xml:ns:common-policy",
    "ext": "http://www.huawei.com/IMS/ATS9900/extension",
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
    """Trimmed character content. The Huawei sample document uses "?" as a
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
