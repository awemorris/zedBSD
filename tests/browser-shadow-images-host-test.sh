#!/bin/sh
# Checks that images inside open and closed shadow trees (svg <image>, <img>,
# <object>, svg <use>, <iframe>) load and render, each requested at most once,
# and that dynamically inserting an svg <image> into a shadow root also renders.
# Last line: browser-shadow-images-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-shadow-images-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-shadow-images.XXXXXX") || exit 1
fi
name=browser-shadow-images-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/run.py" <<'PY'
import http.server, struct, subprocess, sys, threading, zlib
from collections import Counter

def make_png(rgb):
    w, h = 40, 40
    rows = b''.join(b'\0' + bytes(rgb) * w for _ in range(h))
    chunks = [
        (b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)),
        (b'IDAT', zlib.compress(rows)),
        (b'IEND', b''),
    ]
    return b'\x89PNG\r\n\x1a\n' + b''.join(
        struct.pack('>I', len(b)) + k + b + struct.pack('>I', zlib.crc32(k + b)) for k, b in chunks
    )

RED_PNG = make_png((255, 0, 0))
GREEN_PNG = make_png((0, 200, 0))
BLUE_PNG = make_png((0, 0, 255))
USE_SVG = b'<svg xmlns="http://www.w3.org/2000/svg" width="40" height="40"><rect id="r" width="40" height="40" fill="#00c800"/></svg>'
FRAME_HTML = b'<!DOCTYPE html><body style="margin:0"><img src="/frame-img.png" width="40" height="40"></body>'

HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<style>body{margin:0;background:#fff}div{position:absolute;width:40px;height:40px}</style>
<div id="light" style="left:0;top:0"><svg width="40" height="40"><image width="40" height="40" href="/light.png"/></svg><object data="/l-obj.png" width="40" height="40"></object></div>
<div id="open" style="left:50px;top:0"></div>
<div id="closed" style="left:100px;top:0"></div>
<div id="dyn" style="left:150px;top:0"></div>
<div id="extra" style="left:0;top:50px;width:200px;height:40px"></div>
<script>
document.getElementById('open').attachShadow({mode:'open'}).innerHTML = '<svg width="40" height="40"><image width="40" height="40" href="/open.png"/></svg>';
document.getElementById('closed').attachShadow({mode:'closed'}).innerHTML = '<svg width="40" height="40"><image width="40" height="40" href="/closed.png"/></svg>';
var dr = document.getElementById('dyn').attachShadow({mode:'open'});
var er = document.getElementById('extra').attachShadow({mode:'open'});
er.innerHTML = '<img src="/s-img.png" width="40" height="40"><object data="/s-obj.png" width="40" height="40"></object><svg width="40" height="40"><use href="/s-use.svg#r"/></svg><iframe src="/s-frame.html" width="40" height="40" style="border:0"></iframe>';
setTimeout(function() {
  dr.innerHTML = '<svg width="40" height="40"><image width="40" height="40" href="/dyn.png"/></svg>';
}, 50);
</script>'''

COUNTS = Counter()

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        COUNTS[p] += 1
        if p == '/':
            code, ct, body = 200, 'text/html', HTML
        elif p in ('/light.png', '/open.png', '/closed.png', '/s-img.png', '/s-obj.png', '/l-obj.png', '/frame-img.png'):
            code, ct, body = 200, 'image/png', RED_PNG
        elif p == '/dyn.png':
            code, ct, body = 200, 'image/png', BLUE_PNG
        elif p == '/s-use.svg':
            code, ct, body = 200, 'image/svg+xml', USE_SVG
        elif p == '/s-frame.html':
            code, ct, body = 200, 'text/html', FRAME_HTML
        else:
            code, ct, body = 404, 'text/plain', b''
        self.send_response(code)
        self.send_header('Content-Type', ct)
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()

ppm = sys.argv[2]
r = subprocess.run(
    [sys.argv[1], '--render', '--async', '--settle-ms=2000', '--width=200', '--height=100',
     '--output=' + ppm, 'http://127.0.0.1:%d/' % srv.server_port],
    capture_output=True, text=True, errors='replace', timeout=30
)
if r.returncode != 0:
    print(r.stdout + r.stderr)
    sys.exit(1)

data = open(ppm, 'rb').read()
i = 0
tokens = []
while len(tokens) < 4:
    while data[i:i+1] in b' \t\r\n': i += 1
    if data[i:i+1] == b'#':
        while data[i:i+1] != b'\n': i += 1
        continue
    j = i
    while data[j:j+1] not in b' \t\r\n': j += 1
    tokens.append(data[i:j])
    i = j
i += 1
w, h = int(tokens[1]), int(tokens[2])
px = data[i:]
def at(x, y):
    o = (y * w + x) * 3
    return (px[o], px[o+1], px[o+2])

checks = [
    ('light', at(20, 20), (255, 0, 0)),
    ('open', at(70, 20), (255, 0, 0)),
    ('closed', at(120, 20), (255, 0, 0)),
    ('dyn', at(170, 20), (0, 0, 255)),
]
bad = 0
for label, got, want in checks:
    if got != want:
        print('PIXEL FAIL', label, got, want)
        bad += 1

for path in ('/light.png', '/open.png', '/closed.png', '/dyn.png', '/s-img.png', '/s-use.svg', '/s-frame.html', '/frame-img.png'):
    if COUNTS[path] != 1:
        print('COUNT FAIL', path, COUNTS[path])
        bad += 1
if COUNTS['/s-obj.png'] == 0 or COUNTS['/s-obj.png'] != COUNTS['/l-obj.png']:
    print('OBJ COUNT FAIL', COUNTS['/s-obj.png'], COUNTS['/l-obj.png'])
    bad += 1

if bad:
    print('ALL COUNTS:', dict(COUNTS))
    sys.exit(1)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser" "$work/out.ppm"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
