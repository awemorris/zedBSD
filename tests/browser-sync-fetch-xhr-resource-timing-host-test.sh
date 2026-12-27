#!/bin/sh
# Verifies that fetch() and XMLHttpRequest (both async and sync) record
# PerformanceResourceTiming entries in synchronous --run mode as well as --async.
# Last line: browser-sync-fetch-xhr-resource-timing-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-sync-fetch-xhr-resource-timing-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-sync-fetch-xhr-resource-timing-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-sync-rt.XXXXXX") || exit 1
fi

cat > "$work/server.py" <<'PY'
import http.server, sys

port_file = sys.argv[1]

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            body = (
                '<!doctype html><meta charset="utf-8"><body><script>'
                'var sx = new XMLHttpRequest();'
                'sx.open("GET", "/xhr-sync.txt", false);'
                'sx.send();'
                'var ax = new XMLHttpRequest();'
                'ax.open("GET", "/xhr-async.txt", true);'
                'var pXhr = new Promise(function(res) { ax.onload = res; ax.send(); });'
                'var pFetch = fetch("/fetch.txt").then(function(r) { return r.text(); });'
                'Promise.all([pXhr, pFetch]).then(function() {'
                '  var names = performance.getEntriesByType("resource").map(function(e) { return e.name; });'
                '  var hasF = names.some(function(n) { return n.indexOf("/fetch.txt") >= 0; });'
                '  var hasA = names.some(function(n) { return n.indexOf("/xhr-async.txt") >= 0; });'
                '  var hasS = names.some(function(n) { return n.indexOf("/xhr-sync.txt") >= 0; });'
                '  console.log((hasF && hasA && hasS ? "PASS" : "FAIL") + " fetch=" + hasF + " xhrA=" + hasA + " xhrS=" + hasS);'
                '});'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path in ('/fetch.txt', '/xhr-async.txt', '/xhr-sync.txt'):
            body = b'ok'
            self.send_response(200)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()

srv = http.server.HTTPServer(('127.0.0.1', 0), Handler)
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

for mode in sync async; do
	out="$work/$mode.out"
	if [ "$mode" = async ]; then
		timeout 60 "$browser" --run --async --settle-ms=500 "http://127.0.0.1:$port/index.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	else
		timeout 60 "$browser" --run --settle-ms=500 "http://127.0.0.1:$port/index.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	fi
	line=$(grep -m1 -E '^(PASS|FAIL) ' "$out" || true)
	echo "$mode: $line"
	case "$line" in
		PASS\ *) ;;
		*) echo "$name: FAIL ($mode)"; exit 1 ;;
	esac
done
echo "$name: PASS"
exit 0
