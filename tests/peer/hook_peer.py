"""Stub external-policy-hook HTTP handler for mod_mmtel integration tests.

Deliberately NOT a reference handler -- no XML parsing, no real policy logic.
Mode is picked once from argv[1] at process start (same convention as
mmtel_peer.py) and every request for the process's lifetime gets that mode's
canned plan. A scenario that needs a different mode restarts the process
(stop_hook_peer; start_hook_peer <newmode>), mirroring scenario_degraded's
stop_peer/start_peer dance.

Usage: hook_peer.py [continue|oir|reject|forward|malformed_crlf|garbage|huge]
"""
import http.server
import json
import sys

MODE = sys.argv[1] if len(sys.argv) > 1 else "continue"
PORT = 8088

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

        if MODE == "garbage":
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
    http.server.HTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
