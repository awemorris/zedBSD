#!/bin/sh
# Verifies <embed> single-fetch image adoption, off-thread raster decoding
# with header size probing, single load/error delivery when an <object> shares
# an in-flight <img> URL, and waiting-element detach / data-replace lifetimes.
# Last line: browser-object-image-adopt-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-image-adopt-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-object-image-adopt-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-obj-adopt.XXXXXX") || exit 1
	cleanup_work=1
fi

cat > "$work/server.py" <<'PY'
import http.server, json, struct, sys, threading, time, zlib

port_file = sys.argv[1]
hits_file = sys.argv[2]

def make_png(w, h):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    raw = b''.join(b'\x00' + b'\xff\x00\x00\xff' * w for _ in range(h))
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')

PNG2 = make_png(2, 2)
PNG64 = make_png(64, 64)

lock = threading.Lock()
hits = {'emb': 0, 'big': 0, 'shared': 0, 'shared_fail': 0, 'shared_rem': 0, 'shared_rep': 0}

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
                '<!doctype html><meta charset="utf-8"><body style="margin:0">'
                '<script>'
                'var ev = {embL:0, embE:0, bigL:0, bigE:0, shL:0, shE:0, sfL:0, sfE:0, remL:0, remE:0, repL:0, repE:0};'
                'setTimeout(function() {'
                '  var rem = document.getElementById("rem");'
                '  if (rem) rem.remove();'
                '  var rep = document.getElementById("rep");'
                '  if (rep) rep.data = "/big.png";'
                '  var junk = [];'
                '  for (var i = 0; i < 2000; i++) junk.push({a: i, b: "x" + i});'
                '}, 40);'
                'function done() {'
                '  var emb = document.getElementById("emb").getBoundingClientRect();'
                '  var big = document.getElementById("big").getBoundingClientRect();'
                '  console.log("RES emb=" + Math.round(emb.width) + "x" + Math.round(emb.height) +'
                '    " big=" + Math.round(big.width) + "x" + Math.round(big.height) +'
                '    " ev=" + JSON.stringify(ev));'
                '}'
                'window.addEventListener("load", function() { setTimeout(done, 150); });'
                '</script>'
                '<embed id="emb" src="/emb.png" onload="ev.embL++" onerror="ev.embE++">'
                '<object id="big" data="/big.png" onload="ev.bigL++" onerror="ev.bigE++"></object>'
                '<img src="/shared.png">'
                '<object id="sh" data="/shared.png" onload="ev.shL++" onerror="ev.shE++"></object>'
                '<img src="/shared-fail.png">'
                '<object id="sf" data="/shared-fail.png" onload="ev.sfL++" onerror="ev.sfE++"></object>'
                '<img src="/shared-rem.png">'
                '<object id="rem" data="/shared-rem.png" onload="ev.remL++" onerror="ev.remE++"></object>'
                '<img src="/shared-rep.png">'
                '<object id="rep" data="/shared-rep.png" onload="ev.repL++" onerror="ev.repE++"></object>'
                '</body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/emb.png':
            with lock:
                hits['emb'] += 1
                save_hits()
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(PNG2)))
            self.end_headers()
            self.wfile.write(PNG2)
        elif self.path == '/big.png':
            with lock:
                hits['big'] += 1
                save_hits()
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(PNG64)))
            self.end_headers()
            self.wfile.write(PNG64)
        elif self.path in ('/shared.png', '/shared-rem.png', '/shared-rep.png'):
            key = {'/shared.png': 'shared', '/shared-rem.png': 'shared_rem', '/shared-rep.png': 'shared_rep'}[self.path]
            with lock:
                hits[key] += 1
                n = hits[key]
                save_hits()
            if n == 1:
                time.sleep(0.20)
            self.send_response(200)
            self.send_header('Content-Type', 'image/png')
            self.send_header('Content-Length', str(len(PNG2)))
            self.end_headers()
            self.wfile.write(PNG2)
        elif self.path == '/shared-fail.png':
            with lock:
                hits['shared_fail'] += 1
                n = hits['shared_fail']
                save_hits()
            if n == 1:
                time.sleep(0.15)
                self.send_response(404)
                self.end_headers()
            else:
                self.send_response(200)
                self.send_header('Content-Type', 'image/png')
                self.send_header('Content-Length', str(len(PNG2)))
                self.end_headers()
                self.wfile.write(PNG2)
        else:
            self.send_response(404)
            self.end_headers()

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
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

out="$work/out.txt"
timeout 60 "$browser" --run --async --settle-ms=800 "http://127.0.0.1:$port/index.html" > "$out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}

line=$(grep -m1 '^RES ' "$out" || true)
hits=$(cat "$hits_file" 2>/dev/null || true)
echo "$line | hits=$hits"

"$py" - "$line" "$hits" <<'PY' || { echo "$name: FAIL"; exit 1; }
import json, re, sys
line, hits_s = sys.argv[1], sys.argv[2]
m = re.match(r'^RES emb=(\d+x\d+) big=(\d+x\d+) ev=(\{.*\})$', line)
if not m:
    sys.exit(1)
emb, big, ev = m.group(1), m.group(2), json.loads(m.group(3))
hits = json.loads(hits_s)
ok = (
    emb == '2x2' and
    big == '64x64' and
    hits.get('emb') == 1 and
    ev.get('embL') == 1 and ev.get('embE') == 0 and
    ev.get('bigL') == 1 and ev.get('bigE') == 0 and
    ev.get('shL') == 1 and ev.get('shE') == 0 and
    ev.get('sfL') == 0 and ev.get('sfE') == 1 and
    ev.get('remL') == 0 and ev.get('remE') == 0 and
    ev.get('repL') == 1 and ev.get('repE') == 0
)
sys.exit(0 if ok else 1)
PY

echo "$name: PASS"
exit 0
