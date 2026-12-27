#!/bin/sh
# Verifies Fetch CORS check rejection when a response (final or intermediate
# redirect hop) contains multiple Access-Control-Allow-Origin or
# Access-Control-Allow-Credentials header lines, including empty values,
# across css, script, module, img, font, fetch, and XHR in sync and async modes.
# Last line: browser-cors-duplicate-header-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cors-duplicate-header-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-cors-duplicate-header-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cors-dup.XXXXXX") || exit 1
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
    'txt': ('text/plain', b'OK'),
}
EXT_OF = {'css': 'css', 'script': 'js', 'module': 'mjs', 'img': 'png', 'font': 'ttf', 'fetch': 'txt', 'xhr': 'txt'}

ports = {}
lock = threading.Lock()
state = {'hits': {}}

def save_state():
    with open(state_file, 'w') as sf:
        json.dump(state, sf, sort_keys=True)

def bump(key):
    with lock:
        state['hits'][key] = state['hits'].get(key, 0) + 1
        save_state()

def send_cors_headers(h, mode, originA, cred):
    if mode == 'ok':
        if cred:
            h.send_header('Access-Control-Allow-Origin', originA)
            h.send_header('Access-Control-Allow-Credentials', 'true')
        else:
            h.send_header('Access-Control-Allow-Origin', '*')
    elif mode == 'dup_acao_star':
        h.send_header('Access-Control-Allow-Origin', '*')
        h.send_header('Access-Control-Allow-Origin', '*')
    elif mode == 'dup_acao_orig':
        h.send_header('Access-Control-Allow-Origin', originA)
        h.send_header('Access-Control-Allow-Origin', originA)
        if cred:
            h.send_header('Access-Control-Allow-Credentials', 'true')
    elif mode == 'dup_acao_empty_star':
        h.send_header('Access-Control-Allow-Origin', '')
        h.send_header('Access-Control-Allow-Origin', '*')
    elif mode == 'dup_acao_star_empty':
        h.send_header('Access-Control-Allow-Origin', '*')
        h.send_header('Access-Control-Allow-Origin', '')
    elif mode == 'dup_acac_true':
        h.send_header('Access-Control-Allow-Origin', originA)
        h.send_header('Access-Control-Allow-Credentials', 'true')
        h.send_header('Access-Control-Allow-Credentials', 'true')
    elif mode == 'dup_acac_empty_true':
        h.send_header('Access-Control-Allow-Origin', originA)
        h.send_header('Access-Control-Allow-Credentials', '')
        h.send_header('Access-Control-Allow-Credentials', 'true')

def make_handler(role):
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            full = self.path
            p = full.split('?')[0]
            q = ('?' + full.split('?', 1)[1]) if '?' in full else ''
            pA, pB = ports['A'], ports['B']
            originA = 'http://127.0.0.1:%d' % pA

            if role == 'A' and p.startswith('/page/'):
                _, _, stage, mode, cred_s = p.split('/')
                cred = (cred_s == 'cred')
                cred_attr = 'use-credentials' if cred else 'anonymous'
                fetch_cred = 'include' if cred else 'omit'
                xhr_cred = 'true' if cred else 'false'

                def u(kind):
                    ext = EXT_OF[kind]
                    return 'http://127.0.0.1:%d/%s/%s/%s/%s.%s%s' % (pB, stage, mode, cred_s, kind, ext, q)

                if cred:
                    body = (
                        '<!doctype html><meta charset="utf-8"><head><script>'
                        'var R = {}, done = false;'
                        'function emit() { if (!done) { done = true; console.log("ROW " + JSON.stringify(R)); } }'
                        'function m(k, v) { R[k] = v; if (Object.keys(R).length === 5) emit(); }'
                        'setTimeout(emit, 600);'
                        '</script>'
                        '<link rel="stylesheet" crossorigin="%s" href="%s" onload="m(\'css\',\'ok\')" onerror="m(\'css\',\'err\')">'
                        '<script crossorigin="%s" src="%s" onload="m(\'script\',\'ok\')" onerror="m(\'script\',\'err\')"></script>'
                        '</head><body>'
                        '<img crossorigin="%s" src="%s" onload="m(\'img\',\'ok\')" onerror="m(\'img\',\'err\')">'
                        '<script>'
                        'fetch("%s", {mode: "cors", credentials: "%s"}).then(function(r) { m("fetch", r.ok ? "ok" : "err"); }, function() { m("fetch", "err"); });'
                        'var x = new XMLHttpRequest(); x.withCredentials = %s; x.open("GET", "%s");'
                        'x.onload = function() { m("xhr", x.status === 200 ? "ok" : "err"); };'
                        'x.onerror = function() { m("xhr", "err"); }; x.send();'
                        '</script></body>' % (
                            cred_attr, u('css'), cred_attr, u('script'), cred_attr, u('img'),
                            u('fetch'), fetch_cred, xhr_cred, u('xhr')
                        )
                    ).encode('utf-8')
                else:
                    body = (
                        '<!doctype html><meta charset="utf-8"><head><script>'
                        'var R = {}, done = false;'
                        'function emit() { if (!done) { done = true; console.log("ROW " + JSON.stringify(R)); } }'
                        'function m(k, v) { R[k] = v; if (Object.keys(R).length === 7) emit(); }'
                        'setTimeout(emit, 600);'
                        '</script>'
                        '<link rel="stylesheet" crossorigin="%s" href="%s" onload="m(\'css\',\'ok\')" onerror="m(\'css\',\'err\')">'
                        '<script crossorigin="%s" src="%s" onload="m(\'script\',\'ok\')" onerror="m(\'script\',\'err\')"></script>'
                        '<script type="module" src="%s" onload="m(\'module\',\'ok\')" onerror="m(\'module\',\'err\')"></script>'
                        '</head><body>'
                        '<img crossorigin="%s" src="%s" onload="m(\'img\',\'ok\')" onerror="m(\'img\',\'err\')">'
                        '<script>'
                        'new FontFace("tf", "url(\\"%s\\")").load().then(function() { m("font", "ok"); }, function() { m("font", "err"); });'
                        'fetch("%s", {mode: "cors", credentials: "%s"}).then(function(r) { m("fetch", r.ok ? "ok" : "err"); }, function() { m("fetch", "err"); });'
                        'var x = new XMLHttpRequest(); x.withCredentials = %s; x.open("GET", "%s");'
                        'x.onload = function() { m("xhr", x.status === 200 ? "ok" : "err"); };'
                        'x.onerror = function() { m("xhr", "err"); }; x.send();'
                        '</script></body>' % (
                            cred_attr, u('css'), cred_attr, u('script'), u('module'), cred_attr, u('img'),
                            u('font'), u('fetch'), fetch_cred, xhr_cred, u('xhr')
                        )
                    ).encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            parts = p.strip('/').split('/')
            if len(parts) == 4 and parts[0] in ('fin', 'hop', 'f'):
                stage, mode, cred_s, fname = parts
                cred = (cred_s == 'cred')
                ext = fname.split('.')[-1]
                bump('%s:%s:%s:%s%s' % (stage, mode, cred_s, fname, q))

                if stage == 'fin':
                    mime, data = PAYLOADS[ext]
                    self.send_response(200)
                    self.send_header('Content-Type', mime)
                    self.send_header('Content-Length', str(len(data)))
                    send_cors_headers(self, mode, originA, cred)
                    self.end_headers()
                    self.wfile.write(data)
                    return

                if stage == 'hop':
                    self.send_response(302)
                    self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s/%s%s' % (pB, mode, cred_s, fname, q))
                    send_cors_headers(self, mode, originA, cred)
                    self.end_headers()
                    return

                if stage == 'f':
                    mime, data = PAYLOADS[ext]
                    self.send_response(200)
                    self.send_header('Content-Type', mime)
                    self.send_header('Content-Length', str(len(data)))
                    send_cors_headers(self, 'ok', originA, cred)
                    self.end_headers()
                    self.wfile.write(data)
                    return

            self.send_response(404)
            self.end_headers()
    return H

srvs = {}
for role in ('B', 'A'):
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

"$py" - "$browser" "$ports_file" "$state_file" <<'PY'
import json, os, subprocess, sys

browser, ports_file, state_file = sys.argv[1:4]
ports = json.load(open(ports_file))
pA = ports['A']

def run_browser(url, mode_args):
    cmd = [browser, '--run'] + mode_args + ['--settle-ms=800', url]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=30)
    return proc.returncode, proc.stdout + '\n' + proc.stderr

def parse_row(out):
    for line in out.splitlines():
        idx = line.find('ROW ')
        if idx >= 0:
            try:
                return json.loads(line[idx + 4:].strip())
            except Exception:
                pass
    return None

def load_hits():
    if not os.path.exists(state_file):
        return {}
    return json.load(open(state_file)).get('hits', {})

ANON7 = ('css', 'script', 'module', 'img', 'font', 'fetch', 'xhr')
CRED5 = ('css', 'script', 'img', 'fetch', 'xhr')

CASES = [
    ('fin', 'ok',                  'anon', ANON7, 'ok',  False),
    ('fin', 'ok',                  'cred', CRED5, 'ok',  False),
    ('fin', 'dup_acao_star',       'anon', ANON7, 'err', False),
    ('fin', 'dup_acao_orig',       'anon', ANON7, 'err', False),
    ('fin', 'dup_acao_empty_star', 'anon', ANON7, 'err', False),
    ('fin', 'dup_acao_star_empty', 'anon', ANON7, 'err', False),
    ('fin', 'dup_acac_true',       'cred', CRED5, 'err', False),
    ('fin', 'dup_acac_empty_true', 'cred', CRED5, 'err', False),
    ('hop', 'dup_acao_star',       'anon', ANON7, 'err', True),
    ('hop', 'dup_acao_empty_star', 'anon', ANON7, 'err', True),
    ('hop', 'dup_acac_true',       'cred', CRED5, 'err', True),
]

failures = []
for mode_name, mode_args in (('sync', []), ('async', ['--async'])):
    for stage, mode, cred_s, kinds, want, zero_final in CASES:
        url = 'http://127.0.0.1:%d/page/%s/%s/%s?m=%s' % (pA, stage, mode, cred_s, mode_name)
        rc, out = run_browser(url, mode_args)
        row = parse_row(out)
        if rc != 0 or row is None:
            failures.append('%s/%s/%s/%s: rc=%d row=%r' % (mode_name, stage, mode, cred_s, rc, row))
            continue
        for k in kinds:
            if row.get(k) != want:
                failures.append('%s/%s/%s/%s/%s: got=%r want=%r' % (mode_name, stage, mode, cred_s, k, row.get(k), want))
        if zero_final:
            hits = load_hits()
            prefix = 'f:%s:%s:' % (mode, cred_s)
            bad = {k: v for k, v in hits.items() if k.startswith(prefix) and ('?m=' + mode_name) in k}
            if bad:
                failures.append('%s/%s/%s/%s: downstream hit(s) %r' % (mode_name, stage, mode, cred_s, bad))

if failures:
    for f in failures[:20]:
        print('FAIL:', f)
    print('browser-cors-duplicate-header-host-test: FAIL')
    sys.exit(1)

print('browser-cors-duplicate-header-host-test: PASS')
PY
