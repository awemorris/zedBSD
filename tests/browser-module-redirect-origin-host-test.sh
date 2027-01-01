#!/bin/sh
# Verifies that CORS module redirects (A -> B -> A and cross-origin B -> A -> B)
# taint the Origin header to "null" per Fetch HTTP-redirect fetch, allowing
# servers that echo Origin while rejecting fixed-origin ACAO and missing ACAO,
# and that a single hop A -> B keeps the page's origin.
# Last line: browser-module-redirect-origin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-module-redirect-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-module-redirect-origin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-mod-redir.XXXXXX") || exit 1
	cleanup_work=1
fi

cat > "$work/server.py" <<'PY'
import http.server, json, sys, threading

port_file = sys.argv[1]
origins_file = sys.argv[2]

lock = threading.Lock()
origins_seen = {}
hit_counts = {}

def record(tag, origin):
    with lock:
        origins_seen.setdefault(tag, []).append(origin)
        hit_counts[tag] = hit_counts.get(tag, 0) + 1
        with open(origins_file, 'w') as of:
            json.dump(origins_seen, of, sort_keys=True)
        return hit_counts[tag]

ports = {}

def make_handler(role):
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass
        def do_GET(self):
            orig = self.headers.get('Origin')
            full = self.path
            p = full.split('?')[0]
            pA, pB = ports['A'], ports['B']
            originA = 'http://127.0.0.1:%d' % pA
            if role == 'A' and p == '/index.html':
                cases = [
                    ('aba_echo', 'http://127.0.0.1:%d/aba-echo.mjs' % pA),
                    ('aba_fixedA', 'http://127.0.0.1:%d/aba-fixedA.mjs' % pA),
                    ('aba_star', 'http://127.0.0.1:%d/aba-star.mjs' % pA),
                    ('aba_none', 'http://127.0.0.1:%d/aba-none.mjs' % pA),
                    ('ab_echo', 'http://127.0.0.1:%d/ab-echo.mjs' % pA),
                    ('bab_echo', 'http://127.0.0.1:%d/bab-echo.mjs' % pB),
                    ('bab_fixedA', 'http://127.0.0.1:%d/bab-fixedA.mjs' % pB),
                ]
                body = (
                    '<!doctype html><meta charset="utf-8"><body><script type="module">'
                    'const cases = %s;'
                    'const tag = location.search || "?0";'
                    'const res = {};'
                    'for (const [name, url] of cases) {'
                    '  try { const m = await import(url + tag + "&d=1"); res["imp_" + name] = "OK:" + m.v; }'
                    '  catch (e) { res["imp_" + name] = "ERR"; }'
                    '}'
                    'for (const [name, url] of cases) {'
                    '  await new Promise((resolve) => {'
                    '    const s = document.createElement("script");'
                    '    s.type = "module";'
                    '    s.src = url + tag + "&s=1";'
                    '    s.onload = () => { res["scr_" + name] = "OK"; resolve(); };'
                    '    s.onerror = () => { res["scr_" + name] = "ERR"; resolve(); };'
                    '    document.head.appendChild(s);'
                    '  });'
                    '}'
                    'console.log("MOD_RES " + JSON.stringify(res));'
                    '</script></body>' % json.dumps(cases)
                ).encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            n = record(role + full, orig)
            if role == 'A' and p in ('/aba-echo.mjs', '/aba-fixedA.mjs', '/aba-star.mjs', '/aba-none.mjs'):
                kind = p[5:-4]
                if n == 1:
                    self.send_response(302)
                    self.send_header('Location', 'http://127.0.0.1:%d/bounce%s' % (pB, full))
                    if orig:
                        self.send_header('Access-Control-Allow-Origin', orig)
                    self.end_headers()
                else:
                    body = b'export const v = 42;\n'
                    self.send_response(200)
                    self.send_header('Content-Type', 'text/javascript')
                    self.send_header('Content-Length', str(len(body)))
                    if kind == 'echo' and orig:
                        self.send_header('Access-Control-Allow-Origin', orig)
                    elif kind == 'fixedA':
                        self.send_header('Access-Control-Allow-Origin', originA)
                    elif kind == 'star':
                        self.send_header('Access-Control-Allow-Origin', '*')
                    self.end_headers()
                    self.wfile.write(body)
                return

            if role == 'B' and p.startswith('/bounce/'):
                target = full[len('/bounce'):]
                self.send_response(302)
                self.send_header('Location', 'http://127.0.0.1:%d%s' % (pA, target))
                if orig:
                    self.send_header('Access-Control-Allow-Origin', orig)
                self.end_headers()
                return

            if role == 'B' and p in ('/bab-echo.mjs', '/bab-fixedA.mjs'):
                kind = p[5:-4]
                if n == 1:
                    self.send_response(302)
                    self.send_header('Location', 'http://127.0.0.1:%d/bounce-b%s' % (pA, full))
                    if orig:
                        self.send_header('Access-Control-Allow-Origin', orig)
                    self.end_headers()
                else:
                    body = b'export const v = 42;\n'
                    self.send_response(200)
                    self.send_header('Content-Type', 'text/javascript')
                    self.send_header('Content-Length', str(len(body)))
                    if kind == 'echo' and orig:
                        self.send_header('Access-Control-Allow-Origin', orig)
                    elif kind == 'fixedA':
                        self.send_header('Access-Control-Allow-Origin', originA)
                    self.end_headers()
                    self.wfile.write(body)
                return

            if role == 'A' and p.startswith('/bounce-b/'):
                target = full[len('/bounce-b'):]
                self.send_response(302)
                self.send_header('Location', 'http://127.0.0.1:%d%s' % (pB, target))
                if orig:
                    self.send_header('Access-Control-Allow-Origin', orig)
                self.end_headers()
                return

            if role == 'A' and p == '/ab-echo.mjs':
                self.send_response(302)
                self.send_header('Location', 'http://127.0.0.1:%d/ab-final.mjs' % pB)
                if orig:
                    self.send_header('Access-Control-Allow-Origin', orig)
                self.end_headers()
                return

            if role == 'B' and p == '/ab-final.mjs':
                body = b'export const v = 42;\n'
                self.send_response(200)
                self.send_header('Content-Type', 'text/javascript')
                self.send_header('Content-Length', str(len(body)))
                if orig:
                    self.send_header('Access-Control-Allow-Origin', orig)
                self.end_headers()
                self.wfile.write(body)
                return

            self.send_response(404)
            self.end_headers()
    return H

srvB = http.server.ThreadingHTTPServer(('127.0.0.1', 0), make_handler('B'))
ports['B'] = srvB.server_address[1]
threading.Thread(target=srvB.serve_forever, daemon=True).start()

srvA = http.server.ThreadingHTTPServer(('127.0.0.1', 0), make_handler('A'))
ports['A'] = srvA.server_address[1]
with open(port_file, 'w') as pf:
    pf.write(str(ports['A']))
srvA.serve_forever()
PY

port_file="$work/port"
origins_file="$work/origins.json"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$port_file" "$origins_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true; [ "$cleanup_work" -eq 1 ] && rm -rf "$work"' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$port_file")

for mode in sync; do
	out="$work/$mode.out"
	timeout 60 "$browser" --run --settle-ms=800 "http://127.0.0.1:$port/index.html?m=sync" > "$out" 2>&1 || {
		echo "$name: FAIL ($mode run)"
		exit 1
	}
	line=$(grep -m1 '^MOD_RES ' "$out" || true)
	echo "$mode: $line"
	"$py" - "$line" "$origins_file" "$port" "$mode" <<'PY' || { echo "$name: FAIL ($mode)"; exit 1; }
import json, sys
line, orig_file, port, mode = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
if not line.startswith('MOD_RES '):
    sys.exit(1)
r = json.loads(line[len('MOD_RES '):])
expect = {
    'imp_aba_echo': 'OK:42',
    'imp_aba_fixedA': 'ERR',
    'imp_aba_star': 'OK:42',
    'imp_aba_none': 'ERR',
    'imp_ab_echo': 'OK:42',
    'imp_bab_echo': 'OK:42',
    'imp_bab_fixedA': 'ERR',
    'scr_aba_echo': 'OK',
    'scr_aba_fixedA': 'ERR',
    'scr_aba_star': 'OK',
    'scr_aba_none': 'ERR',
    'scr_ab_echo': 'OK',
    'scr_bab_echo': 'OK',
    'scr_bab_fixedA': 'ERR',
}
if r != expect:
    sys.exit(1)
with open(orig_file) as f:
    origins = json.load(f)
originA = 'http://127.0.0.1:' + port
for suffix in ('&d=1', '&s=1'):
    if origins.get('A/aba-echo.mjs?m=' + mode + suffix) != [originA, 'null']:
        sys.exit(1)
    if origins.get('B/bab-echo.mjs?m=' + mode + suffix) != [originA, 'null']:
        sys.exit(1)
    if origins.get('B/bab-fixedA.mjs?m=' + mode + suffix) != [originA, 'null']:
        sys.exit(1)
sys.exit(0)
PY
done

echo "$name: PASS"
exit 0
