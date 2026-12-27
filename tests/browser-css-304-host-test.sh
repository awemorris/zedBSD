#!/bin/sh
# Verifies that an unrequested 304 response on <link rel=stylesheet> and
# @import fires load while still enforcing CORS and nosniff checks.
# Last line: browser-css-304-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-304-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-css-304-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-css-304.XXXXXX") || exit 1
	cleanup_work=1
fi

cat > "$work/server.py" <<'PY'
import http.server, sys, threading

port_file = sys.argv[1]

class OtherHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/cors-deny.css':
            self.send_response(304)
            self.send_header('Content-Type', 'text/css')
            self.end_headers()
        elif self.path == '/cors-allow.css':
            self.send_response(304)
            self.send_header('Content-Type', 'text/css')
            self.send_header('Access-Control-Allow-Origin', '*')
            self.end_headers()
        else:
            self.send_response(404)
            self.end_headers()

other = http.server.HTTPServer(('127.0.0.1', 0), OtherHandler)
other_port = other.server_address[1]
threading.Thread(target=other.serve_forever, daemon=True).start()

class MainHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            body = (
                '<!doctype html><meta charset="utf-8"><head>'
                '<script>'
                'var res = {};'
                'function mark(k, v) { res[k] = v; check(); }'
                'function check() {'
                '  if (Object.keys(res).length === 6) {'
                '    var ok = res.plain === "load" && res.imp === "load" && res.styleImp === "load" &&'
                '      res.nosniff === "error" && res.corsDeny === "error" &&'
                '      res.corsAllow === "load";'
                '    console.log((ok ? "PASS" : "FAIL") + " " + JSON.stringify(res));'
                '  }'
                '}'
                '</script>'
                '<link rel="stylesheet" href="/plain.css" onload="mark(\'plain\',\'load\')" onerror="mark(\'plain\',\'error\')">'
                '<link rel="stylesheet" href="/import.css" onload="mark(\'imp\',\'load\')" onerror="mark(\'imp\',\'error\')">'
                '<style onload="mark(\'styleImp\',\'load\')" onerror="mark(\'styleImp\',\'error\')">@import url("/imported.css");</style>'
                '<link rel="stylesheet" href="/nosniff.css" onload="mark(\'nosniff\',\'load\')" onerror="mark(\'nosniff\',\'error\')">'
                '<link rel="stylesheet" crossorigin="anonymous" href="http://127.0.0.1:%d/cors-deny.css" onload="mark(\'corsDeny\',\'load\')" onerror="mark(\'corsDeny\',\'error\')">'
                '<link rel="stylesheet" crossorigin="anonymous" href="http://127.0.0.1:%d/cors-allow.css" onload="mark(\'corsAllow\',\'load\')" onerror="mark(\'corsAllow\',\'error\')">'
                '</head><body>ok</body>' % (other_port, other_port)
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/plain.css':
            self.send_response(304)
            self.send_header('Content-Type', 'text/css')
            self.end_headers()
        elif self.path == '/import.css':
            body = b'@import url("/imported.css"); body { color: green; }\n'
            self.send_response(200)
            self.send_header('Content-Type', 'text/css')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/imported.css':
            self.send_response(304)
            self.send_header('Content-Type', 'text/css')
            self.end_headers()
        elif self.path == '/nosniff.css':
            self.send_response(304)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('X-Content-Type-Options', 'nosniff')
            self.end_headers()
        else:
            self.send_response(404)
            self.end_headers()

srv = http.server.HTTPServer(('127.0.0.1', 0), MainHandler)
with open(port_file, 'w') as pf:
    pf.write(str(srv.server_address[1]))
srv.serve_forever()
PY

port_file="$work/port"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$port_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true; [ "$cleanup_work" -eq 1 ] && rm -rf "$work"' EXIT INT TERM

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
