#!/bin/sh
# Cookies of a server whose clock is not this machine's: an Expires lasts as
# long here as it does by the Date of the response that has it, over the
# redirects of a sign-in.  Without a Date it is a time of this machine's.
# Last line: browser-cookie-clock-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cookie-clock-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
browser="${BROWSER:-$root/build/browser-linux/bin/browser}"
name=browser-cookie-clock-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 - "$browser" "$name" <<'PY'
import http.server
import subprocess
import sys
import threading
import time

browser, name = sys.argv[1:3]
seen = {}

# The cookies each answer sets: a name and its expiry in seconds from the server's time.
COOKIES = [("short", 600), ("hour", 3600), ("days", 432000), ("past", -600), ("long", -7200)]


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        # /set/<offset or none> sets the cookies and leads on; /see tells which came back.
        parts = self.path.strip("/").split("/")
        if parts[0] not in ("set", "see"):
            self.send_response_only(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        offset = 0 if parts[1] == "none" else int(parts[1])
        now = time.time() + offset
        if parts[0] == "set":
            self.send_response_only(302)
            if parts[1] != "none":
                self.send_header("Date", time.strftime("%a, %d %b %Y %H:%M:%S GMT", time.gmtime(now)))
            for cookie, after in COOKIES:
                when = time.strftime("%a, %d-%b-%Y %H:%M:%S GMT", time.gmtime(now + after))
                self.send_header("Set-Cookie", f"{cookie}=1; expires={when}; path=/; HttpOnly")
            self.send_header("Set-Cookie", "age=1; max-age=60; path=/; HttpOnly")
            self.send_header("Location", "/see/" + parts[1])
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        seen[parts[1]] = sorted(part.split("=")[0] for part in self.headers.get("Cookie", "").split("; "))
        self.send_response_only(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", "2")
        self.end_headers()
        self.wfile.write(b"ok")


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
failed = 0
for offset in ("none", "0", "-32400", "32400"):
    subprocess.run([browser, "--threads", "--run", "--settle-ms=300",
                    f"http://127.0.0.1:{server.server_address[1]}/set/{offset}"],
                   capture_output=True, timeout=60)
    good = seen.get(offset) == ["age", "days", "hour", "short"]
    print(("ok " if good else "FAIL ") + offset, seen.get(offset))
    failed += not good
server.shutdown()
print(f"{name}: " + ("FAIL" if failed else "PASS"))
sys.exit(1 if failed else 0)
PY
