#!/bin/sh
# Verifies that cross-origin web fonts send an Origin header and require CORS
# permission, while same-origin and data: URL fonts continue to load normally.
# Last line: browser-font-cors-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-cors-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font_file="$root/userland/desktop/fonts/mahora/Mahora-Mono.ttf"
name=browser-font-cors-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -r "$font_file" ] || { echo "$name: FAIL (font)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-font-cors.XXXXXX") || exit 1
fi

cat > "$work/server.py" <<'PY'
import base64, http.server, json, sys, threading

font_path = sys.argv[1]
port_file = sys.argv[2]
log_file = sys.argv[3]
with open(font_path, 'rb') as fh:
    font_bytes = fh.read()
font_b64 = base64.b64encode(font_bytes).decode('ascii')

origins = {}
port_b = [0]

class HandlerB(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        origins[self.path] = self.headers.get('Origin', '')
        with open(log_file, 'w') as lf:
            json.dump(origins, lf)
        self.send_response(200)
        self.send_header('Content-Type', 'font/ttf')
        if self.path == '/allow.ttf':
            self.send_header('Access-Control-Allow-Origin', '*')
        self.send_header('Content-Length', str(len(font_bytes)))
        self.end_headers()
        self.wfile.write(font_bytes)

class HandlerA(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/same.ttf':
            self.send_response(200)
            self.send_header('Content-Type', 'font/ttf')
            self.send_header('Content-Length', str(len(font_bytes)))
            self.end_headers()
            self.wfile.write(font_bytes)
        elif self.path == '/index.html':
            b = port_b[0]
            body = (
                '<!doctype html><meta charset="utf-8"><body><script>'
                'var res = {};'
                'function testFace(name, src) {'
                '  var ff = new FontFace(name, "url(" + src + ")");'
                '  document.fonts.add(ff);'
                '  return ff.load().then(function() { res[name] = "loaded"; }, function() { res[name] = "rejected"; });'
                '}'
                'Promise.all(['
                '  testFace("noacao", "http://127.0.0.1:' + str(b) + '/deny.ttf"),'
                '  testFace("acao", "http://127.0.0.1:' + str(b) + '/allow.ttf"),'
                '  testFace("same", "/same.ttf"),'
                '  testFace("data", "data:font/ttf;base64,' + font_b64 + '")'
                ']).then(function() {'
                '  console.log("CORS_RES noacao=" + res.noacao + " acao=" + res.acao + " same=" + res.same + " data=" + res.data);'
                '});'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.end_headers()

with open(log_file, 'w') as lf:
    json.dump(origins, lf)
srv_b = http.server.HTTPServer(('127.0.0.1', 0), HandlerB)
port_b[0] = srv_b.server_address[1]
srv_a = http.server.HTTPServer(('127.0.0.1', 0), HandlerA)
threading.Thread(target=srv_b.serve_forever, daemon=True).start()
with open(port_file, 'w') as pf:
    pf.write(f"{srv_a.server_address[1]} {port_b[0]}\n")
srv_a.serve_forever()
PY

port_file="$work/ports"
log_file="$work/origins.json"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$font_file" "$port_file" "$log_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
read port_a port_b < "$port_file"

for mode in async sync; do
	out="$work/$mode.out"
	if [ "$mode" = async ]; then
		timeout 60 "$browser" --run --async --settle-ms=500 "http://127.0.0.1:$port_a/index.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	else
		timeout 60 "$browser" --run --settle-ms=500 "http://127.0.0.1:$port_a/index.html" > "$out" 2>&1 || {
			echo "$name: FAIL ($mode run)"
			exit 1
		}
	fi
	line=$(grep -m1 '^CORS_RES ' "$out" || true)
	orig=$(cat "$log_file")
	echo "$mode: $line | origins=$orig"
	case "$line" in
		"CORS_RES noacao=rejected acao=loaded same=loaded data=loaded") ;;
		*) echo "$name: FAIL ($mode result)"; exit 1 ;;
	esac
	case "$orig" in
		*"http://127.0.0.1:$port_a"*) ;;
		*) echo "$name: FAIL ($mode origin header)"; exit 1 ;;
	esac
done
echo "$name: PASS"
exit 0
