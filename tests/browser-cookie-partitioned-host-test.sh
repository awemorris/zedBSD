#!/bin/sh
# Partitioned cookies: one is another cookie than the one of its name without
# the attribute, so that a site that sets both, or removes one of them, keeps
# the other (a sign-in that leads back until it finds its cookie would never
# end); one set inside another site's page stays there.
# Last line: browser-cookie-partitioned-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cookie-partitioned-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER:-$root/build/browser-linux/bin/browser}"
name=browser-cookie-partitioned-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 - "$browser" "$name" <<'PY'
import http.server
import subprocess
import sys
import threading

browser, name = sys.argv[1:3]
seen = {}
EACH = "; path=/; secure; HttpOnly; SameSite=None"
GONE = "; expires=Thu, 01-Jan-1970 00:00:00 GMT" + EACH

# What the site sets in a page of its own, and then inside a page of another site.
TOP = ["plain=1" + EACH, "plain=" + GONE + "; Partitioned",
       "parted=1" + EACH + "; Partitioned", "parted=" + GONE,
       "both=1" + EACH, "both=22" + EACH + "; Partitioned", "both=333" + EACH + "; Partitioned",
       "open=1; path=/; Partitioned"]
FRAME = ["both=4444" + EACH + "; Partitioned", "inner=1" + EACH + "; Partitioned"]

# What each request of the site must carry.
WANT = {"/top": ["both=1", "both=333", "parted=1", "plain=1"],
        "/framed": ["both=1", "both=4444", "inner=1", "plain=1"],
        "/again": ["both=1", "both=333", "parted=1", "plain=1"]}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        port = self.server.server_address[1]
        site, other = f"http://127.0.0.1:{port}", f"http://localhost:{port}"
        cookies, place = {"/": (TOP, "/top"), "/top": ([], other + "/outer"),
                          "/frame": (FRAME, "/framed")}.get(self.path, ([], None))
        body = b"<!doctype html>"
        if self.path in WANT:
            seen[self.path] = sorted(self.headers.get("Cookie", "").split("; "))
        if self.path == "/outer":
            body += (f"<body><iframe src='{site}/frame'></iframe><script>onload = () => "
                     f"setTimeout(() => {{ location.href = '{site}/again'; }}, 200)</script>").encode()
        self.send_response(302 if place else 200)
        for cookie in cookies:
            self.send_header("Set-Cookie", cookie)
        if place:
            self.send_header("Location", place)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
subprocess.run([browser, "--threads", "--run", "--follow=1", "--settle-ms=1500",
                f"http://127.0.0.1:{server.server_address[1]}/"], capture_output=True, timeout=60)
server.shutdown()
failed = 0
for path, want in WANT.items():
    good = seen.get(path) == want
    print(("ok " if good else "FAIL ") + path, seen.get(path))
    failed += not good
print(f"{name}: " + ("FAIL" if failed else "PASS"))
sys.exit(1 if failed else 0)
PY
