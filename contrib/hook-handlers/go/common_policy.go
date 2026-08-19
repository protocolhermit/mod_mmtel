// Package main implements common-policy ruleset evaluation for distinctive
// ringing condition matching.
package main

// EvalRuleset walks a <urn:ruleset> node's <urn:rule> children in document
// order and returns the <urn:actions> of the first whose <urn:conditions>
// matches callerURI, or nil if none matches.
//
// Ceiling: only two condition shapes are implemented --
// <urn:identity><urn:one id="..."/></urn:identity> (exact SIP URI match) and
// <urn:identity><urn:many/></urn:identity> (wildcard) -- because those are
// the only two the distinctive-ringing use case (spec 7.2) needs. The
// common-policy grammar defines other condition types (sphere, validity,
// and-groups, ...); add a branch to conditionsMatch when a rule that needs
// one shows up. An empty or missing <urn:conditions> matches unconditionally,
// per common-policy semantics (RFC 4745 4).
func EvalRuleset(ruleset *Node, callerURI string) *Node {
	if ruleset == nil {
		return nil
	}
	rules := ruleset.FindAll(nsURN, "rule")
	for i := range rules {
		rule := rules[i]
		cond := rule.Find(nsURN, "conditions")
		if conditionsMatch(cond, callerURI) {
			return rule.Find(nsURN, "actions")
		}
	}
	return nil
}

func conditionsMatch(cond *Node, callerURI string) bool {
	if cond == nil {
		return true
	}
	identity := cond.Find(nsURN, "identity")
	if identity == nil {
		return true
	}
	if identity.Find(nsURN, "many") != nil {
		return true
	}
	for _, one := range identity.FindAll(nsURN, "one") {
		if one.Attr("id") == callerURI {
			return true
		}
	}
	return false
}
