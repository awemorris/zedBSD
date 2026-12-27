#!/bin/sh
# Checks that Sec-Fetch-* metadata headers are sent to trustworthy loopback
# HTTP origins on document navigation, post-redirect navigation, subresource
# scripts, and fetch() requests.
# Last line: browser-http-sec-fetch-loopback-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-http-sec-fetch-loopback-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-http-sec-fetch-loopback}
name=browser-http-sec-fetch-loopback-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'PY'
import http.server
import json
import sys

port_file = sys.argv[1]
log_file = sys.argv[2]
records = {}

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def record(self, path):
        records[path] = {
            "site": self.headers.get("Sec-Fetch-Site", ""),
            "mode": self.headers.get("Sec-Fetch-Mode", ""),
            "user": self.headers.get("Sec-Fetch-User", ""),
            "dest": self.headers.get("Sec-Fetch-Dest", ""),
        }
        with open(log_file, "w") as fp:
            json.dump(records, fp)

    def do_GET(self):
        self.record(self.path)
        if self.path == "/start":
            self.send_response(302)
            self.send_header("Location", "/page")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path == "/page":
            body = (
                b"<!doctype html><meta charset=utf-8>"
                b"<script src='/sub.js'></script>"
                b"<script>fetch('/api').then(function(r){return r.text();}).then(function(t){console.log('API:' + t);});</script>"
            )
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/sub.js":
            body = b"console.log('SUB:ok');"
            self.send_response(200)
            self.send_header("Content-Type", "application/javascript")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/api":
            body = b"ok"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_response(404)
        self.send_header("Content-Length", "0")
        self.end_headers()

srv = http.server.HTTPServer(("127.0.0.1", 0), Handler)
with open(port_file, "w") as fp:
    fp.write(str(srv.server_address[1]))
srv.serve_forever()
PY

rm -f "$work/port" "$work/log.json"
/usr/bin/python3 "$work/server.py" "$work/port" "$work/log.json" &
spid=$!
trap 'kill "$spid" 2>/dev/null; wait "$spid" 2>/dev/null' EXIT INT TERM

i=0
while [ ! -s "$work/port" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
port=$(cat "$work/port" 2>/dev/null)
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

timeout 30 "$browser" --run --settle-ms=800 --width=400 --height=300 "http://127.0.0.1:$port/start" > "$work/test.out" 2>&1

/usr/bin/python3 - "$work/log.json" <<'PY'
import json, sys

with open(sys.argv[1]) as fp:
    rec = json.load(fp)

failed = 0
def check(path, key, expected):
    global failed
    got = rec.get(path, {}).get(key, "<missing>")
    if got == expected:
        print(f"PASS {path}:{key}={got}")
    else:
        print(f"FAIL {path}:{key}: expected {expected!r}, got {got!r}")
        failed = 1

check("/start", "site", "none")
check("/start", "mode", "navigate")
check("/start", "user", "?1")
check("/start", "dest", "document")

check("/page", "site", "none")
check("/page", "mode", "navigate")
check("/page", "user", "?1")
check("/page", "dest", "document")

check("/sub.js", "site", "same-origin")
check("/sub.js", "mode", "no-cors")
check("/sub.js", "user", "")
check("/sub.js", "dest", "script")

check("/api", "site", "same-origin")
check("/api", "mode", "cors")
check("/api", "user", "")
check("/api", "dest", "empty")

sys.exit(failed)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
