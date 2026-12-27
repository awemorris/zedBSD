#!/bin/sh
# Verifies that an <img> inside a same-origin iframe preserves its loaded
# naturalWidth after <base> insertion or history.replaceState changes the
# iframe document's base URL.
# Last line: browser-iframe-img-base-epoch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-img-base-epoch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-iframe-img-base-epoch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-iframe-img-base-epoch.XXXXXX") || exit 1
fi

cat > "$work/server.py" <<'PY'
import base64, http.server, sys

port_file = sys.argv[1]
png_bytes = base64.b64decode(
    'iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAADklEQVR4nGP4z8DAwMAAABQAAQ8p1eQAAAAASUVORK5CYII='
)

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            body = b'<!doctype html><meta charset="utf-8"><body><iframe src="/sub/frame.html"></iframe></body>'
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/sub/frame.html':
            body = (
                '<!doctype html><meta charset="utf-8"><body>'
                '<img id="im" src="pic.png">'
                '<script>'
                'window.addEventListener("load", function() {'
                '  var w0 = im.naturalWidth;'
                '  history.replaceState(null, "", "/other/moved.html");'
                '  var w1 = im.naturalWidth;'
                '  var b = document.createElement("base");'
                '  b.href = "/missing/";'
                '  document.head.appendChild(b);'
                '  var w2 = im.naturalWidth;'
                '  var ok = (w0 === 2 && w1 === 2 && w2 === 2);'
                '  console.log((ok ? "PASS" : "FAIL") + " w0=" + w0 + " w1=" + w1 + " w2=" + w2);'
                '});'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/sub/pic.png':
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(png_bytes)))
            self.end_headers()
            self.wfile.write(png_bytes)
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
