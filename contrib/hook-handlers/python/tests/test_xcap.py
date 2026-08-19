import xcap
from fixtures import fixture_services, load_fixture


def test_find_locates_mmtelservices_through_soap_wrapper():
    assert fixture_services() is not None


def test_find_returns_none_for_absent_element():
    root = load_fixture()
    assert xcap.find(root, ".//xcap:no-such-element") is None


def test_attr_reads_active_flag():
    services = fixture_services()
    restrict = xcap.find(services, "xcap:complete-originating-identity-restriction")
    oir = xcap.find(restrict, "xcap:originating-identity-presentation-restriction")
    assert xcap.attr(oir, "active") == "true"
    assert xcap.attr(oir, "no-such-attr") == ""


def test_text_treats_placeholder_as_absent():
    services = fixture_services()
    ext = xcap.find(services, "xcap:MMTel-extension")
    basic = xcap.find(ext, "xcap:basic-part")
    assert xcap.text(xcap.find(basic, "xcap:charge-source-code")) == ""
    assert xcap.text(xcap.find(basic, "xcap:first-level-bill-group")) == "VIP"


def test_text_on_none_node():
    assert xcap.text(None) == ""


def test_findall_returns_every_rule():
    services = fixture_services()
    complete = xcap.find(services, "ext:complete-distinctive-ringing")
    dr = xcap.find(complete, "ext:distinctive-ringing")
    ruleset = xcap.find(dr, "urn:ruleset")
    rules = xcap.findall(ruleset, "urn:rule")
    assert len(rules) == 2
    assert xcap.attr(rules[0], "id") == "vip-caller"
    assert xcap.attr(rules[1], "id") == "default"


def test_find_locates_element_nested_deeper_than_direct_child():
    doc = '''<xcap:MMTelServices xmlns:xcap="http://uri.etsi.org/ngn/params/xml/simservs/xcap">
  <xcap:wrapper>
    <xcap:complete-originating-identity-restriction>
      <xcap:originating-identity-presentation-restriction active="true"/>
    </xcap:complete-originating-identity-restriction>
  </xcap:wrapper>
</xcap:MMTelServices>'''
    root = xcap.parse(doc)
    restrict = xcap.find(root, "xcap:complete-originating-identity-restriction")
    assert restrict is not None
    oir = xcap.find(restrict, "xcap:originating-identity-presentation-restriction")
    assert oir is not None
    assert xcap.attr(oir, "active") == "true"
