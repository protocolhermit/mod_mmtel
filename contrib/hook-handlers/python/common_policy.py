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
