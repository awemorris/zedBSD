#!/bin/sh
# Verifies that dynamically inserting a CSP <meta> element after load does not
# cause an already-loaded SVG <image> to be fetched a second time.
# Last line: browser-svg-image-dynamic-csp-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-image-dynamic-csp-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-image-dynamic-csp-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-csp.XXXXXX") || exit 1
	cleanup_work=1
fi

cat > "$work/server.py" <<'PY'
import http.server, json, struct, sys, zlib

port_file = sys.argv[1]
hits_file = sys.argv[2]

def make_png(w, h):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    raw = b''.join(b'\x00' + b'\x00\xff\x00\xff' * w for _ in range(h))
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')

PNG2 = make_png(2, 2)
hits = {'svg': 0, 'svg_cors': 0, 'html': 0}

def save_hits():
    with open(hits_file, 'w') as hf:
        json.dump(hits, hf, sort_keys=True)

save_hits()

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            body = (
                '<!doctype html><meta charset="utf-8"><head></head><body>'
                '<img src="/html.png">'
                '<svg width="20" height="20">'
                '<image href="/svg.png" width="2" height="2"/>'
                '<image href="/svg-cors.png" crossorigin="anonymous" width="2" height="2"/>'
                '</svg>'
                '<script>'
                'window.addEventListener("load", function() {'
                '  var m = document.createElement("meta");'
                '  m.httpEquiv = "Content-Security-Policy";'
                '  m.content = "img-src *";'
                '  document.head.appendChild(m);'
                '  void document.body.offsetWidth;'
                '  setTimeout(function() {'
                '    void document.body.offsetWidth;'
                '    console.log("DONE");'
                '  }, 100);'
                '});'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path in ('/svg.png', '/svg-cors.png', '/html.png'):
            key = {'/svg.png': 'svg', '/svg-cors.png': 'svg_cors', '/html.png': 'html'}[self.path]
            hits[key] += 1
            save_hits()
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(PNG2)))
            self.end_headers()
            self.wfile.write(PNG2)
        else:
            self.send_response(404)
            self.end_headers()

srv = http.server.HTTPServer(('127.0.0.1', 0), Handler)
with open(port_file, 'w') as pf:
    pf.write(str(srv.server_address[1]))
srv.serve_forever()
PY

port_file="$work/port"
hits_file="$work/hits.json"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$port_file" "$hits_file" &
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
done

hits=$(cat "$hits_file" 2>/dev/null || true)
echo "hits=$hits"
"$py" - "$hits" <<'PY' || { echo "$name: FAIL"; exit 1; }
import json, sys
h = json.loads(sys.argv[1])
ok = h.get('svg') == 2 and h.get('svg_cors') == 2 and h.get('html') == 2
sys.exit(0 if ok else 1)
PY

echo "$name: PASS"
exit 0
