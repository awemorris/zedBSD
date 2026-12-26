#!/bin/sh
# Checks on the Linux host that a meta Content-Security-Policy pragma in an XML
# document is applied once when an earlier script moves the meta element inside
# head before its turn in document order, and that a later script moving it
# again applies it a second time as in HTML.
# Last line: browser-xml-meta-policy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xml-meta-policy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-xml-meta-policy-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import base64
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0

GIF = base64.b64decode("R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7")
XHTML = "http://www.w3.org/1999/xhtml"

DOCUMENTS = {}
CASES = {}


def xhtml(head_body, body):
    return (
        '<?xml version="1.0" encoding="UTF-8"?>'
        '<html xmlns="%s"><head id="h">%s</head><body>%s</body></html>'
        % (XHTML, head_body, body)
    )


def listener_script(extra=""):
    return (
        '<script><![CDATA['
        'window.__hits = 0;'
        'document.addEventListener("securitypolicyviolation", function(e) {'
        '  if (e.blockedURI && e.blockedURI.indexOf("/pic.gif") !== -1) {'
        '    window.__hits++;'
        '  }'
        '});'
        '%s'
        ']]></script>' % extra
    )


def report_script():
    return (
        '<script><![CDATA['
        'setTimeout(function() { console.log("hits " + window.__hits); }, 250);'
        ']]></script>'
    )


# 1. Plain XML meta CSP: single violation for the blocked image.
DOCUMENTS["/plain.xhtml"] = (
    "application/xhtml+xml; charset=utf-8",
    xhtml(
        listener_script()
        + '<meta id="m" http-equiv="Content-Security-Policy" content="img-src \'none\'" />',
        '<img src="/pic.gif" />' + report_script(),
    ),
)
CASES["xml-meta-plain"] = ("/plain.xhtml", 1)

# 2. Earlier script moves a later meta inside head before its turn: still applied once.
DOCUMENTS["/move-before-turn.xhtml"] = (
    "application/xhtml+xml; charset=utf-8",
    xhtml(
        listener_script(
            'var m = document.getElementById("m");'
            'document.getElementById("h").appendChild(m);'
        )
        + '<meta id="m" http-equiv="Content-Security-Policy" content="img-src \'none\'" />',
        '<img src="/pic.gif" />' + report_script(),
    ),
)
CASES["xml-meta-move-before-turn"] = ("/move-before-turn.xhtml", 1)

# 3. Earlier script updates content on a later meta before its turn: still applied once.
DOCUMENTS["/attr-before-turn.xhtml"] = (
    "application/xhtml+xml; charset=utf-8",
    xhtml(
        listener_script(
            'var m = document.getElementById("m");'
            'm.setAttribute("content", "img-src \'none\'");'
        )
        + '<meta id="m" http-equiv="Content-Security-Policy" content="img-src \'self\'" />',
        '<img src="/pic.gif" />' + report_script(),
    ),
)
CASES["xml-meta-attr-before-turn"] = ("/attr-before-turn.xhtml", 1)

# 4. Earlier script removes a later meta before its turn: not applied.
DOCUMENTS["/remove-before-turn.xhtml"] = (
    "application/xhtml+xml; charset=utf-8",
    xhtml(
        listener_script(
            'var m = document.getElementById("m");'
            'm.parentNode.removeChild(m);'
        )
        + '<meta id="m" http-equiv="Content-Security-Policy" content="img-src \'none\'" />',
        '<img src="/pic.gif" />' + report_script(),
    ),
)
CASES["xml-meta-remove-before-turn"] = ("/remove-before-turn.xhtml", 0)

# 5. Later script moves an already-applied meta inside head again: applied twice.
DOCUMENTS["/move-after-turn.xhtml"] = (
    "application/xhtml+xml; charset=utf-8",
    xhtml(
        listener_script()
        + '<meta id="m" http-equiv="Content-Security-Policy" content="img-src \'none\'" />'
        + '<script><![CDATA['
        'var m = document.getElementById("m");'
        'document.getElementById("h").appendChild(m);'
        ']]></script>',
        '<img src="/pic.gif" />' + report_script(),
    ),
)
CASES["xml-meta-move-after-turn"] = ("/move-after-turn.xhtml", 2)


def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        if self.path in DOCUMENTS:
            kind, body = DOCUMENTS[self.path]
            payload = body.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(payload)))
            try:
                self.end_headers()
                self.wfile.write(payload)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if self.path == "/pic.gif":
            self.send_response(200)
            self.send_header("Content-Type", "image/gif")
            self.send_header("Content-Length", str(len(GIF)))
            try:
                self.end_headers()
                self.wfile.write(GIF)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        self.send_response(404)
        self.end_headers()


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()

try:
    for case, (path, expected) in CASES.items():
        url = "http://127.0.0.1:%d%s" % (server.server_port, path)
        result = subprocess.run(
            [browser, "--threads", "--run", "--settle-ms=600", url],
            cwd=work,
            capture_output=True,
            text=True,
            errors="replace",
            timeout=60,
        )
        hits = [
            int(line.split()[1])
            for line in result.stdout.splitlines()
            if line.startswith("hits ")
        ]
        got = hits[-1] if hits else -1
        check(
            result.returncode == 0 and got == expected,
            "%s: got %d, expected %d%s"
            % (case, got, expected, "" if result.returncode == 0 else " (exit %d)" % result.returncode),
        )
finally:
    server.shutdown()
    server.server_close()

print("browser-xml-meta-policy-host-test: %s" % ("PASS" if failures == 0 else "FAIL"))
sys.exit(0 if failures == 0 else 1)
PY
