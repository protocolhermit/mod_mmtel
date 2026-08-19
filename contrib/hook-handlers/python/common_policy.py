"""Evaluator for urn:ietf:params:xml:ns:common-policy <urn:ruleset> blocks.

Ceiling: only two condition shapes are implemented --
<urn:identity><urn:one id="..."/></urn:identity> (exact SIP URI match) and
<urn:identity><urn:many/></urn:identity> (wildcard) -- the two the
distinctive-ringing use case (spec 7.2) needs. common-policy defines other
condition types (sphere, validity, and-groups, ...); add a branch to
_conditions_match when a rule that needs one shows up. An empty or missing
<urn:conditions> matches unconditionally, per common-policy semantics
(RFC 4745 4).
"""
import xcap


def eval_ruleset(ruleset, caller_uri: str):
    """Returns the <urn:actions> node of the first matching rule, or None."""
    if ruleset is None:
        return None
    for rule in xcap.findall(ruleset, "urn:rule"):
        cond = xcap.find(rule, "urn:conditions")
        if _conditions_match(cond, caller_uri):
            return xcap.find(rule, "urn:actions")
    return None


def _conditions_match(cond, caller_uri: str) -> bool:
    if cond is None:
        return True
    identity = xcap.find(cond, "urn:identity")
    if identity is None:
        return True
    if xcap.find(identity, "urn:many") is not None:
        return True
    return any(xcap.attr(one, "id") == caller_uri for one in xcap.findall(identity, "urn:one"))
