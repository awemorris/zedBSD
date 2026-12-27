#!/bin/sh
# Verifies Fetch tainted-origin ("Origin: null") enforcement across all CORS
# subresource types (font, img, script, module, stylesheet, preload) in both
# sync (--run) and async (--run --async) modes, plus Vary: Origin cache
# separation and anonymous cookie stripping on A -> B -> A.
# Last line: browser-cors-redirect-origin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cors-redirect-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-cors-redirect-origin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cors-redir.XXXXXX") || exit 1
	cleanup_work=1
fi

cat > "$work/server.py" <<'PY'
import glob, http.server, json, struct, sys, threading, zlib

ports_file = sys.argv[1]
state_file = sys.argv[2]

fonts = glob.glob('/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf')
FONT_BYTES = open(fonts[0], 'rb').read()

def make_png(w, h):
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff)
    raw = b''.join(b'\x00' + b'\xff\x00\x00\xff' * w for _ in range(h))
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 6, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b'')

PNG_BYTES = make_png(4, 4)

PAYLOADS = {
    'ttf': ('font/ttf', FONT_BYTES),
    'png': ('image/png', PNG_BYTES),
    'js':  ('text/javascript', b'window.__ok = true;\n'),
    'mjs': ('text/javascript', b'export const v = 42;\n'),
    'css': ('text/css', b'body { color: rgb(1, 2, 3); }\n'),
    'pcss': ('text/css', b'#p { color: rgb(4, 5, 6); }\n'),
}

EXT_OF = {'font': 'ttf', 'img': 'png', 'script': 'js', 'module': 'mjs', 'css': 'css', 'preload': 'pcss'}

ports = {}
lock = threading.Lock()
state = {'hits': {}, 'origins': {}, 'cookies': {}}

def save_state():
    with open(state_file, 'w') as sf:
        json.dump(state, sf, sort_keys=True)

def bump(key, orig, cookie):
    with lock:
        state['hits'][key] = state['hits'].get(key, 0) + 1
        state['origins'].setdefault(key, []).append(orig)
        state['cookies'].setdefault(key, []).append(cookie)
        save_state()
        return state['hits'][key]

def make_handler(role):
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass
        def send_acao(self, acao, orig, originA):
            if acao == 'echo' and orig:
                self.send_header('Access-Control-Allow-Origin', orig)
            elif acao == 'fixedA':
                self.send_header('Access-Control-Allow-Origin', originA)
            elif acao == 'star':
                self.send_header('Access-Control-Allow-Origin', '*')
        def do_GET(self):
            orig = self.headers.get('Origin')
            cookie = self.headers.get('Cookie')
            full = self.path
            p = full.split('?')[0]
            q = ('?' + full.split('?', 1)[1]) if '?' in full else ''
            pA, pB, pC = ports['A'], ports['B'], ports['C']
            originA = 'http://127.0.0.1:%d' % pA

            if role == 'A' and p.startswith('/page/'):
                _, _, chain, acao = p.split('/')
                def url_for(kind):
                    ext = EXT_OF[kind]
                    if chain in ('abc', 'bab'):
                        return 'http://127.0.0.1:%d/start/%s/%s/%s.%s%s' % (pB, chain, acao, kind, ext, q)
                    return 'http://127.0.0.1:%d/start/%s/%s/%s.%s%s' % (pA, chain, acao, kind, ext, q)

                body = (
                    '<!doctype html><meta charset="utf-8"><head>'
                    '<script>'
                    'document.cookie = "sid=secret; path=/";'
                    'var R = {}; var printed = false;'
                    'function emit() { if (!printed) { printed = true; console.log("ROW " + JSON.stringify(R)); } }'
                    'function mark(k, v) { R[k] = v; if (Object.keys(R).length === 6) emit(); }'
                    'setTimeout(emit, 500);'
                    '</script>'
                    '<link rel="preload" as="style" crossorigin="anonymous" href="%s" onload="mark(\'preload\',\'ok\')" onerror="mark(\'preload\',\'err\')">'
                    '<link rel="stylesheet" crossorigin="anonymous" href="%s" onload="mark(\'css\',\'ok\')" onerror="mark(\'css\',\'err\')">'
                    '<script crossorigin="anonymous" src="%s" onload="mark(\'script\',\'ok\')" onerror="mark(\'script\',\'err\')"></script>'
                    '<script type="module" src="%s" onload="mark(\'module\',\'ok\')" onerror="mark(\'module\',\'err\')"></script>'
                    '</head><body>'
                    '<img crossorigin="anonymous" src="%s" onload="mark(\'img\',\'ok\')" onerror="mark(\'img\',\'err\')">'
                    '<script>'
                    'new FontFace("tfont", "url(\\"%s\\")").load().then('
                    '  function() { mark("font", "ok"); },'
                    '  function() { mark("font", "err"); }'
                    ');'
                    '</script></body>' % (
                        url_for('preload'), url_for('css'),
                        url_for('script'), url_for('module'), url_for('img'), url_for('font')
                    )
                ).encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if role == 'A' and p == '/vary-page':
                body = (
                    '<!doctype html><meta charset="utf-8"><body><script>'
                    'var V = {};'
                    'function done(k, v) { V[k] = v; if (V.direct && V.redir) console.log("VARY " + JSON.stringify(V)); }'
                    'var s1 = document.createElement("script");'
                    's1.crossOrigin = "anonymous";'
                    's1.src = "http://127.0.0.1:%d/vary.js%s";'
                    's1.onload = function() {'
                    '  done("direct", "ok");'
                    '  var s2 = document.createElement("script");'
                    '  s2.crossOrigin = "anonymous";'
                    '  s2.src = "http://127.0.0.1:%d/to-vary%s";'
                    '  s2.onload = function() { done("redir", "ok"); };'
                    '  s2.onerror = function() { done("redir", "err"); };'
                    '  document.head.appendChild(s2);'
                    '};'
                    's1.onerror = function() { done("direct", "err"); done("redir", "skip"); };'
                    'document.head.appendChild(s1);'
                    '</script></body>' % (pC, q, pB, q)
                ).encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if role == 'B' and p == '/to-vary':
                self.send_response(302)
                self.send_header('Location', 'http://127.0.0.1:%d/vary.js%s' % (pC, q))
                if orig:
                    self.send_header('Access-Control-Allow-Origin', orig)
                self.end_headers()
                return

            if role == 'C' and p == '/vary.js':
                bump('C:/vary.js' + q, orig, cookie)
                body = b'window.__vary = true;\n'
                self.send_response(200)
                self.send_header('Content-Type', 'text/javascript')
                self.send_header('Content-Length', str(len(body)))
                self.send_header('Cache-Control', 'max-age=60')
                self.send_header('Vary', 'Origin')
                if orig:
                    self.send_header('Access-Control-Allow-Origin', orig)
                self.end_headers()
                self.wfile.write(body)
                return

            parts = p.strip('/').split('/')
            if len(parts) == 4 and parts[0] in ('start', 'hop2', 'final'):
                stage, chain, acao, fname = parts
                ext = fname.split('.')[-1]
                n = bump(role + ':' + full, orig, cookie)

                if stage == 'start':
                    if chain == 'abc' and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/final/%s/%s/%s%s' % (pC, chain, acao, fname, q))
                        if orig:
                            self.send_header('Access-Control-Allow-Origin', orig)
                        self.end_headers()
                        return
                    if chain == 'ab' and role == 'A':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/final/%s/%s/%s%s' % (pB, chain, acao, fname, q))
                        if orig:
                            self.send_header('Access-Control-Allow-Origin', orig)
                        self.end_headers()
                        return
                    if chain == 'aba' and role == 'A':
                        if n == 1:
                            self.send_response(302)
                            self.send_header('Location', 'http://127.0.0.1:%d/hop2/%s/%s/%s%s' % (pB, chain, acao, fname, q))
                            if orig:
                                self.send_header('Access-Control-Allow-Origin', orig)
                            self.end_headers()
                            return
                        stage = 'final'
                    if chain == 'bab' and role == 'B':
                        if n == 1:
                            self.send_response(302)
                            self.send_header('Location', 'http://127.0.0.1:%d/hop2/%s/%s/%s%s' % (pA, chain, acao, fname, q))
                            if orig:
                                self.send_header('Access-Control-Allow-Origin', orig)
                            self.end_headers()
                            return
                        stage = 'final'

                if stage == 'hop2':
                    if chain == 'aba' and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/start/%s/%s/%s%s' % (pA, chain, acao, fname, q))
                        if orig:
                            self.send_header('Access-Control-Allow-Origin', orig)
                        self.end_headers()
                        return
                    if chain == 'bab' and role == 'A':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/start/%s/%s/%s%s' % (pB, chain, acao, fname, q))
                        if orig:
                            self.send_header('Access-Control-Allow-Origin', orig)
                        self.end_headers()
                        return

                if stage == 'final':
                    mime, data = PAYLOADS[ext]
                    self.send_response(200)
                    self.send_header('Content-Type', mime)
                    self.send_header('Content-Length', str(len(data)))
                    self.send_acao(acao, orig, originA)
                    self.end_headers()
                    self.wfile.write(data)
                    return

            self.send_response(404)
            self.end_headers()
    return H

srvs = {}
for role in ('C', 'B', 'A'):
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), make_handler(role))
    ports[role] = s.server_address[1]
    srvs[role] = s
    threading.Thread(target=s.serve_forever, daemon=True).start()

with open(ports_file, 'w') as pf:
    json.dump(ports, pf)
threading.Event().wait()
PY

ports_file="$work/ports.json"
state_file="$work/state.json"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$ports_file" "$state_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true; [ "$cleanup_work" -eq 1 ] && rm -rf "$work"' EXIT INT TERM

i=0
while [ ! -s "$ports_file" ] && [ "$i" -lt 50 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$ports_file" ] || { echo "$name: FAIL (server)"; exit 1; }

"$py" - "$browser" "$ports_file" "$state_file" "$work" <<'PY' || { echo "$name: FAIL"; exit 1; }
import json, subprocess, sys

browser, ports_file, state_file, work = sys.argv[1:5]
ports = json.load(open(ports_file))
pA = ports['A']
originA = 'http://127.0.0.1:%d' % pA

CHAINS = ['abc', 'bab', 'aba', 'ab']
ACAOS  = ['echo', 'fixedA', 'star', 'none']

def expected_row(chain, acao):
    tainted = chain in ('abc', 'bab', 'aba')
    if acao == 'none':
        base = 'err'
    elif acao == 'star':
        base = 'ok'
    elif acao == 'echo':
        base = 'ok'
    else:  # fixedA
        base = 'err' if tainted else 'ok'
    row = {k: base for k in ('css', 'font', 'img', 'module', 'preload', 'script')}
    # Single-hop or cross-URL module redirects stay rejected (URL changes).
    if chain in ('abc', 'ab'):
        row['module'] = 'err'
    return row

failures = 0
for mode in ('sync', 'async'):
    extra = ['--async'] if mode == 'async' else []
    for chain in CHAINS:
        for acao in ACAOS:
            url = 'http://127.0.0.1:%d/page/%s/%s?m=%s' % (pA, chain, acao, mode)
            p = subprocess.run(
                [browser, '--run'] + extra + ['--settle-ms=800', url],
                capture_output=True, text=True, errors='replace', timeout=60
            )
            row = None
            for line in (p.stdout + '\n' + p.stderr).splitlines():
                if line.startswith('ROW '):
                    row = json.loads(line[4:])
                    break
            exp = expected_row(chain, acao)
            if p.returncode != 0 or row != exp:
                print('FAIL %s %s/%s: got=%s exp=%s rc=%d' % (mode, chain, acao, row, exp, p.returncode))
                failures += 1
            else:
                print('ok: %s %s/%s -> %s' % (mode, chain, acao, json.dumps(row, sort_keys=True)))

    # Vary: Origin cache test (direct Origin: A vs A->B->C Origin: null to same URL C/vary.js).
    vurl = 'http://127.0.0.1:%d/vary-page?m=%s' % (pA, mode)
    vp = subprocess.run(
        [browser, '--run'] + extra + ['--settle-ms=800', vurl],
        capture_output=True, text=True, errors='replace', timeout=60
    )
    vrow = None
    for line in (vp.stdout + '\n' + vp.stderr).splitlines():
        if line.startswith('VARY '):
            vrow = json.loads(line[5:])
            break
    if vp.returncode != 0 or vrow != {'direct': 'ok', 'redir': 'ok'}:
        print('FAIL %s vary: got=%s rc=%d' % (mode, vrow, vp.returncode))
        failures += 1
    else:
        print('ok: %s vary -> %s' % (mode, json.dumps(vrow, sort_keys=True)))

st = json.load(open(state_file))
for mode in ('sync', 'async'):
    # Verify Origin headers and anonymous cookie drop on A -> B -> A returning to A.
    for fname in ('script.js', 'module.mjs', 'img.png', 'css.css', 'font.ttf'):
        key = 'A:/start/aba/echo/%s?m=%s' % (fname, mode)
        origs = st['origins'].get(key)
        cookies = st['cookies'].get(key)
        if origs != [originA, 'null']:
            print('FAIL %s origin %s: got=%s' % (mode, key, origs))
            failures += 1
        if not cookies or len(cookies) < 2 or cookies[1] is not None:
            print('FAIL %s cookie %s: got=%s' % (mode, key, cookies))
            failures += 1
    # Verify Vary: Origin hit C twice (Origin: A, then Origin: null).
    vkey = 'C:/vary.js?m=%s' % mode
    vorigs = st['origins'].get(vkey)
    if vorigs != [originA, 'null']:
        print('FAIL %s vary origins: got=%s' % (mode, vorigs))
        failures += 1

sys.exit(0 if failures == 0 else 1)
PY

echo "$name: PASS"
exit 0
