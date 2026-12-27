#!/bin/sh
# Verifies that stale <object> and <embed> image watches are dropped when a new
# load starts (HTML, slower image, 404), when data/src is removed, or when an
# element is detached and reinserted while an older shared image is in flight.
# Last line: browser-object-stale-watch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-stale-watch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-object-stale-watch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-obj-stale.XXXXXX") || exit 1
	cleanup_work=1
fi

cat > "$work/server.py" <<'PY'
import http.server, struct, sys, threading, time, zlib

port_file = sys.argv[1]

def make_png(w, h):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    raw = b''.join(b'\x00' + b'\xff\x00\x00\xff' * w for _ in range(h))
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')

PNG2 = make_png(2, 2)
PNG64 = make_png(64, 64)
HTML_SUB = b'<!doctype html><meta charset="utf-8"><p>sub</p>'

lock = threading.Lock()
hits = {}
old_done = threading.Event()

INDEX_HTML = (
    '<!doctype html><meta charset="utf-8"><body style="margin:0">'
    '<script>'
    'var seq = {'
    '  objHtml:[], embHtml:[],'
    '  objSlow:[], embSlow:[],'
    '  obj404:[], emb404:[],'
    '  objClr:[], embClr:[],'
    '  objReins:[], embReins:[],'
    '  objReinsNew:[], embReinsNew:[]'
    '};'
    'function rec(k, ev, el) {'
    '  if (k === "objSlow" || k === "embSlow" || k === "objReinsNew" || k === "embReinsNew") {'
    '    var r = el.getBoundingClientRect();'
    '    seq[k].push(ev + ":" + Math.round(r.width) + "x" + Math.round(r.height));'
    '  } else {'
    '    seq[k].push(ev);'
    '  }'
    '}'
    'setTimeout(function() {'
    '  var im = document.createElement("img");'
    '  im.id = "oldImg";'
    '  im.width = 2;'
    '  im.height = 2;'
    '  im.src = "/old-shared.png";'
    '  document.body.appendChild(im);'
    '}, 10);'
    'setTimeout(function() {'
    '  var specs = ['
    '    ["object","objHtml","data"], ["embed","embHtml","src"],'
    '    ["object","objSlow","data"], ["embed","embSlow","src"],'
    '    ["object","obj404","data"],  ["embed","emb404","src"],'
    '    ["object","objClr","data"],  ["embed","embClr","src"],'
    '    ["object","objReins","data"],["embed","embReins","src"],'
    '    ["object","objReinsNew","data"],["embed","embReinsNew","src"]'
    '  ];'
    '  for (var i = 0; i < specs.length; i++) {'
    '    (function(tag, id, attr) {'
    '      var el = document.createElement(tag);'
    '      el.id = id;'
    '      el.setAttribute(attr, "/old-shared.png");'
    '      el.addEventListener("load", function() { rec(id, "load", el); });'
    '      el.addEventListener("error", function() { rec(id, "error", el); });'
    '      document.body.appendChild(el);'
    '    })(specs[i][0], specs[i][1], specs[i][2]);'
    '  }'
    '}, 40);'
    'setTimeout(function() {'
    '  document.getElementById("objHtml").data = "/sub.html";'
    '  document.getElementById("embHtml").src = "/sub.html";'
    '  document.getElementById("objSlow").data = "/new-obj-slow.png";'
    '  document.getElementById("embSlow").src = "/new-emb-slow.png";'
    '  document.getElementById("obj404").data = "/missing-obj";'
    '  document.getElementById("emb404").src = "/missing-emb";'
    '  document.getElementById("objClr").removeAttribute("data");'
    '  document.getElementById("embClr").removeAttribute("src");'
    '  var o = document.getElementById("objReins");'
    '  o.remove(); o.removeAttribute("data"); document.body.appendChild(o);'
    '  var e = document.getElementById("embReins");'
    '  e.remove(); e.removeAttribute("src"); document.body.appendChild(e);'
    '  var on = document.getElementById("objReinsNew");'
    '  on.remove(); on.data = "/new-obj-reins.png"; document.body.appendChild(on);'
    '  var en = document.getElementById("embReinsNew");'
    '  en.remove(); en.src = "/new-emb-reins.png"; document.body.appendChild(en);'
    '}, 140);'
    'setTimeout(function() {'
    '  console.log("RES " + JSON.stringify(seq));'
    '}, 1200);'
    '</script>'
    '</body>'
).encode('utf-8')

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/index.html':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(INDEX_HTML)))
            self.end_headers()
            self.wfile.write(INDEX_HTML)
        elif self.path == '/sub.html':
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(HTML_SUB)))
            self.end_headers()
            self.wfile.write(HTML_SUB)
        elif self.path == '/old-shared.png':
            with lock:
                n = hits.get(self.path, 0) + 1
                hits[self.path] = n
            if n == 1:
                time.sleep(0.35)
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(PNG2)))
            self.end_headers()
            self.wfile.write(PNG2)
            self.wfile.flush()
            if n == 1:
                old_done.set()
        elif self.path in ('/new-obj-slow.png', '/new-emb-slow.png', '/new-obj-reins.png', '/new-emb-reins.png'):
            old_done.wait(timeout=2.0)
            time.sleep(0.40)
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(PNG64)))
            self.end_headers()
            self.wfile.write(PNG64)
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
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true; [ "$cleanup_work" -eq 1 ] && rm -rf "$work"' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$port_file")

out="$work/out.txt"
timeout 60 "$browser" --run --async --settle-ms=1800 "http://127.0.0.1:$port/index.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	cat "$out"
	exit 1
}

line=$(grep -m1 '^RES ' "$out" || true)
echo "$line"

"$py" - "$line" <<'PY' || { echo "$name: FAIL"; exit 1; }
import json, sys
line = sys.argv[1]
if not line.startswith('RES '):
    sys.exit(1)
seq = json.loads(line[4:])
expected = {
    'objHtml': ['load'],
    'embHtml': ['load'],
    'objSlow': ['load:64x64'],
    'embSlow': ['load:64x64'],
    'obj404': ['error'],
    'emb404': ['error'],
    'objClr': [],
    'embClr': [],
    'objReins': [],
    'embReins': [],
    'objReinsNew': ['load:64x64'],
    'embReinsNew': ['load:64x64'],
}
bad = []
for k, want in expected.items():
    got = seq.get(k)
    if got != want:
        bad.append(f'{k}: got={got} want={want}')
if bad:
    for b in bad:
        print('MISMATCH ' + b)
    sys.exit(1)
PY

echo "$name: PASS"
exit 0
