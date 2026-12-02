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

"""Reference HTTP handler for the mod_mmtel external policy hook (design spec 7).

Reads the raw ProtocolHermit Sh UDA XML forwarded verbatim by mod_mmtel, evaluates
the three demonstrated use cases with real namespace-aware XML parsing
(lxml), and returns an ActionPlan. Unlike tests/peer/hook_peer.py -- a
canned-response stub for integration tests that does no XML parsing -- this
is the reference implementation the spec's design decisions table describes.
"""
import http.server
import json
import sys

import xcap
from contract import UnsupportedHookVersion, action_plan, parse_request
from lxml.etree import XMLSyntaxError
from usecases import build_billing_actions, build_oir_actions, build_ringing_actions

DEFAULT_PORT = 8091


def build_plan(ctx, raw_xml) -> dict:
    """Always returns {"actions": [...]}, actions never omitted -- an absent
    or null actions field fails mm_hook_json_parse_plan's cJSON_Array check
    on the C side (design spec 4.2 rule 5)."""
    actions = []
    if not raw_xml:
        return action_plan(actions)
    try:
        root = xcap.parse(raw_xml)
    except XMLSyntaxError:
        return action_plan(actions)
    services = xcap.find(root, ".//xcap:MMTelServices")
    if services is None:
        return action_plan(actions)
    actions += build_oir_actions(services, ctx)
    actions += build_billing_actions(services)
    actions += build_ringing_actions(services, ctx)
    return action_plan(actions)


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(n)
        try:
            _hook_point, ctx, raw_xml = parse_request(body)
        except (UnsupportedHookVersion, json.JSONDecodeError) as e:
            self.send_response(400)
            self.end_headers()
            self.wfile.write(str(e).encode())
            return

        plan = build_plan(ctx, raw_xml)
        payload = json.dumps(plan).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else DEFAULT_PORT
    http.server.ThreadingHTTPServer(("127.0.0.1", port), Handler).serve_forever()
