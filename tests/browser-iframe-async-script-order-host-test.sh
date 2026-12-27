#!/bin/sh
# Verifies that a parser-inserted <script async src="..."> inside an iframe
# does not block subsequent inline scripts while fetching.
# Last line: browser-iframe-async-script-order-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-async-script-order-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-async-script-order-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-iframe-async-script.XXXXXX") || exit 1
fi

cat > "$work/server.py" <<'PY'
import http.server, sys, time

port_file = sys.argv[1]

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            body = (
                '<!doctype html><meta charset="utf-8"><body>'
                '<iframe src="/frame.html"></iframe>'
                '</body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/frame.html':
            body = (
                '<!doctype html><meta charset="utf-8"><body>'
                '<script>window.order = [];</script>'
                '<script async src="/async.js"></script>'
                '<script>window.order.push("inline");</script>'
                '</body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/async.js':
            time.sleep(0.05)
            body = (
                'window.order.push("async");'
                'var got = window.order.join(",");'
                'console.log((got === "inline,async" ? "PASS" : "FAIL") + " order=" + got);'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'application/javascript')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(port_file, 'w') as pf:
    pf.write(str(srv.server_address[1]))
srv.serve_forever()
PY

port_file="$work/port"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$port_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$port_file")

out="$work/test.out"
timeout 60 "$browser" --run --async --settle-ms=500 "http://127.0.0.1:$port/index.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -m1 -E '^(PASS|FAIL) ' "$out" || true)
echo "$line"
case "$line" in
	PASS\ *) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL"; exit 1 ;;
esac
