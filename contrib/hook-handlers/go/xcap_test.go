// Tests for xcap.go's namespace-aware XML traversal.
package main

import (
	"os"
	"testing"
)

func loadFixture(t *testing.T) *Node {
	t.Helper()
	b, err := os.ReadFile("testdata/huawei_sample.xml")
	if err != nil {
		t.Fatal(err)
	}
	root, err := ParseEnvelope(string(b))
	if err != nil {
		t.Fatal(err)
	}
	return root
}

func TestFindLocatesMMTelServicesThroughSoapWrapper(t *testing.T) {
	root := loadFixture(t)
	services := root.Find(nsXCAP, "MMTelServices")
	if services == nil {
		t.Fatal("expected MMTelServices to be found under the soap envelope")
	}
}

func TestFindReturnsNilForAbsentElement(t *testing.T) {
	root := loadFixture(t)
	if got := root.Find(nsXCAP, "no-such-element"); got != nil {
		t.Fatalf("expected nil, got %+v", got)
	}
}

func TestAttrReadsActiveFlag(t *testing.T) {
	root := loadFixture(t)
	services := root.Find(nsXCAP, "MMTelServices")
	restrict := services.Find(nsXCAP, "complete-originating-identity-restriction")
	oir := restrict.Find(nsXCAP, "originating-identity-presentation-restriction")
	if got := oir.Attr("active"); got != "true" {
		t.Fatalf("active = %q, want true", got)
	}
	if got := oir.Attr("no-such-attr"); got != "" {
		t.Fatalf("missing attr = %q, want empty", got)
	}
}

func TestTextTreatsPlaceholderAsAbsent(t *testing.T) {
	root := loadFixture(t)
	services := root.Find(nsXCAP, "MMTelServices")
	ext := services.Find(nsXCAP, "MMTel-extension")
	basic := ext.Find(nsXCAP, "basic-part")

	if got := Text(basic.Find(nsXCAP, "charge-source-code")); got != "" {
		t.Fatalf("charge-source-code = %q, want empty (placeholder)", got)
	}
	if got := Text(basic.Find(nsXCAP, "first-level-bill-group")); got != "VIP" {
		t.Fatalf("first-level-bill-group = %q, want VIP", got)
	}
}

func TestTextOnNilNode(t *testing.T) {
	if got := Text(nil); got != "" {
		t.Fatalf("Text(nil) = %q, want empty", got)
	}
}

func TestFindAllReturnsEveryRule(t *testing.T) {
	root := loadFixture(t)
	services := root.Find(nsXCAP, "MMTelServices")
	complete := services.Find(nsExt, "complete-distinctive-ringing")
	dr := complete.Find(nsExt, "distinctive-ringing")
	ruleset := dr.Find(nsURN, "ruleset")

	rules := ruleset.FindAll(nsURN, "rule")
	if len(rules) != 2 {
		t.Fatalf("got %d rules, want 2", len(rules))
	}
	if got := rules[0].Attr("id"); got != "vip-caller" {
		t.Fatalf("rules[0] id = %q, want vip-caller", got)
	}
	if got := rules[1].Attr("id"); got != "default" {
		t.Fatalf("rules[1] id = %q, want default", got)
	}
}
