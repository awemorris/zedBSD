#!/bin/sh
# Verifies that an <object data="..."> pointing to an image (with or without
# type="image/png") fetches the URL only once in --async mode, renders its
# intrinsic size, and that text the server forbids sniffing is shown in a frame.
# Last line: browser-object-image-single-fetch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-image-single-fetch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-object-image-single-fetch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-object-single-fetch.XXXXXX") || exit 1
fi

cat > "$work/server.py" <<'PY'
import base64, http.server, json, sys

port_file = sys.argv[1]
log_file = sys.argv[2]
png_bytes = base64.b64decode(
    'iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAEElEQVR4nGP4z8AARAwQCgAf7gP9i18U1AAAAABJRU5ErkJggg=='
)
hits = {'pic': 0, 'pic2': 0, 'nosniff': 0}

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            body = (
                '<!doctype html><meta charset="utf-8"><body>'
                '<object id="o1" data="/pic.png"></object>'
                '<object id="o2" data="/pic2.png" type="image/png"></object>'
                '<object id="o3" data="/nosniff"></object>'
                '<script>'
                'setTimeout(function() {'
                '  var r1 = o1.getBoundingClientRect();'
                '  var r2 = o2.getBoundingClientRect();'
                '  var r3 = o3.getBoundingClientRect();'
                '  console.log("OBJ_SIZE o1=" + Math.round(r1.width) + "x" + Math.round(r1.height) +'
                '    " o2=" + Math.round(r2.width) + "x" + Math.round(r2.height) +'
                '    " o3=" + Math.round(r3.width) + "x" + Math.round(r3.height));'
                '}, 300);'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/pic.png':
            hits['pic'] += 1
            with open(log_file, 'w') as lf:
                json.dump(hits, lf)
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(png_bytes)))
            self.end_headers()
            self.wfile.write(png_bytes)
        elif self.path == '/pic2.png':
            hits['pic2'] += 1
            with open(log_file, 'w') as lf:
                json.dump(hits, lf)
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(png_bytes)))
            self.end_headers()
            self.wfile.write(png_bytes)
        elif self.path == '/nosniff':
            hits['nosniff'] += 1
            with open(log_file, 'w') as lf:
                json.dump(hits, lf)
            self.send_response(200)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('X-Content-Type-Options', 'nosniff')
            self.send_header('Content-Length', str(len(png_bytes)))
            self.end_headers()
            self.wfile.write(png_bytes)
        else:
            self.send_response(404)
            self.end_headers()

with open(log_file, 'w') as lf:
    json.dump(hits, lf)
srv = http.server.HTTPServer(('127.0.0.1', 0), Handler)
with open(port_file, 'w') as pf:
    pf.write(str(srv.server_address[1]))
srv.serve_forever()
PY

port_file="$work/port"
log_file="$work/hits.json"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$port_file" "$log_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 100 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$port_file")

out="$work/test.out"
timeout 60 "$browser" --run --async --settle-ms=600 "http://127.0.0.1:$port/index.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
line=$(grep -m1 '^OBJ_SIZE ' "$out" || true)
hits=$(cat "$log_file")
echo "$line | hits=$hits"
case "$line" in
	"OBJ_SIZE o1=2x2 o2=2x2 o3=300x150"*) ;;
	*) echo "$name: FAIL (size)"; exit 1 ;;
esac
case "$hits" in
	*'"pic": 1'*'"pic2": 1'*'"nosniff": 1'*) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL (hits)"; exit 1 ;;
esac
