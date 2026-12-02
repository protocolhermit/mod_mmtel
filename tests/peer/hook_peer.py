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

"""Stub external-policy-hook HTTP handler for mod_mmtel integration tests.

Deliberately NOT a reference handler -- no XML parsing, no real policy logic.
Mode is picked once from argv[1] at process start (same convention as
mmtel_peer.py) and every request for the process's lifetime gets that mode's
canned plan. A scenario that needs a different mode restarts the process
(stop_hook_peer; start_hook_peer <newmode>), mirroring scenario_degraded's
stop_peer/start_peer dance.

Usage: hook_peer.py [continue|oir|reject|forward|forward_bypass|body_part|media_tap|tap_traversal|malformed_crlf|garbage|huge|hang]
"""
import http.server
import json
import sys
import time

MODE = sys.argv[1] if len(sys.argv) > 1 else "continue"
PORT = 8088
# Task 10: simulates a hung/slow external service for the async worker pool's
# load-bearing test (scenario_hook_async_never_blocks_event_thread). Long
# enough that any accidental synchronous blocking of the event thread shows
# up clearly against a baseline; short enough to keep the test suite fast.
HANG_SECS = 4

PLANS = {
    "continue": {"actions": [{"type": "CONTINUE"}]},
    "oir": {"actions": [
        {"type": "MODIFY_HEADER", "name": "From",
         "value": '"Anonymous" <sip:anonymous@anonymous.invalid>'},
        {"type": "ADD_HEADER", "name": "P-Asserted-Identity",
         "value": "<sip:+911123456789@ims.test>"},
        {"type": "ADD_HEADER", "name": "Privacy", "value": "id"},
        {"type": "EXPORT_VARIABLE", "key": "cdr_custom_oir", "value": "1"},
        {"type": "CONTINUE"},
    ]},
    "reject": {"actions": [
        {"type": "REJECT", "code": 486, "reason": "Busy Here"}]},
    # No @domain on the target: FreeSWITCH's sofia gateway dialstring URL-encodes the '+' in
    # "+E164@host" (becomes %2B, breaking dialplan number matching on the far end) but not in
    # a bare "+E164" -- same reason CDIV targets carry no domain by the time they reach here.
    "forward": {"actions": [
        {"type": "FORWARD", "target": "sip:+911140445070"}]},
    # Non-terminal body/var mutations paired with an explicit CONTINUE, the
    # shape a real handler sends: mutate, then let the pipeline proceed.
    # Field names follow proto/mmtel_hook.proto's BodyAction (content_type/body),
    # which is what a handler written against the published contract emits.
    "body_part": {"actions": [
        {"type": "ADD_BODY_PART", "content_type": "application/pidf+xml",
         "body": "<presence><tuple id=\"t1\"/></presence>"},
        {"type": "CONTINUE"},
    ]},
    "media_tap": {"actions": [
        {"type": "MODIFY_SDP", "body": "taptest"},
        {"type": "CONTINUE"},
    ]},
    # SET_VARIABLE lets a handler set any mmtel_hook_-prefixed key (the
    # carve-out in mm_hook_var_key_ok()) with only a CRLF check on the value --
    # no filename-safety check. Sets mmtel_hook_media_tap directly, bypassing
    # MODIFY_SDP's mm_hook_media_tap_token_ok() validation entirely, to prove
    # mm_hook_media_tap_attach() re-validates the token itself.
    "tap_traversal": {"actions": [
        {"type": "SET_VARIABLE", "key": "mmtel_hook_media_tap",
         "value": "../../../../tmp/mm_fs_traversal_probe"},
        {"type": "CONTINUE"},
    ]},
    # Same carve-out, applied to mmtel_hook_forward: SET_VARIABLE sets it directly
    # with a dial-string leg-injection payload, bypassing FORWARD's own
    # mm_hook_forward_target_ok() validation entirely, to prove mm_services_route()
    # re-validates the value itself before dialing it.
    "forward_bypass": {"actions": [
        {"type": "SET_VARIABLE", "key": "mmtel_hook_forward",
         "value": "+911140445002,{ignore_early_media=false}sofia/gateway/scscf/+911140445099"},
        {"type": "CONTINUE"},
    ]},
    "malformed_crlf": {"actions": [
        {"type": "ADD_HEADER", "name": "X-Bad",
         "value": "ok\r\nRoute: <sip:evil@attacker>"}]},
}


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass  # start_hook_peer redirects stdout to $HOOK_LOG; skip the default access log

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(n).decode("utf-8", "replace")
        print(body, flush=True)   # request JSON, one line per POST -> $HOOK_LOG

        if MODE == "hang":
            time.sleep(HANG_SECS)
            payload = json.dumps(PLANS["continue"]).encode()
        elif MODE == "garbage":
            payload = b"this is not json"
        elif MODE == "huge":
            payload = json.dumps({"actions": [
                {"type": "SET_VARIABLE", "key": "pad", "value": "x" * 200000}]}).encode()
        else:
            payload = json.dumps(PLANS.get(MODE, PLANS["continue"])).encode()

        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)


if __name__ == "__main__":
    # ThreadingHTTPServer, not HTTPServer: "hang" mode needs to hold several
    # concurrent requests open (one per worker thread hitting it at once) --
    # a single-threaded server would itself serialize them and the load-
    # bearing async test (scenario_hook_async_never_blocks_event_thread)
    # would measure the peer's own concurrency limit, not mod_mmtel's.
    http.server.ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
