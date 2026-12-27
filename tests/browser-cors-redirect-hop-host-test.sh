#!/bin/sh
# Verifies intermediate-hop CORS enforcement on cross-origin redirects across
# all CORS subresource types (font, img, script, module, stylesheet, preload),
# credentialed hops, 303 hops, preload retries, and file: pages in both sync
# (--run) and async (--run --async) modes.
# Last line: browser-cors-redirect-hop-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-cors-redirect-hop-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-cors-redirect-hop-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
cleanup_work=0
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-cors-hop.XXXXXX") || exit 1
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
state = {'hits': {}}

def save_state():
    with open(state_file, 'w') as sf:
        json.dump(state, sf, sort_keys=True)

def bump(key):
    with lock:
        state['hits'][key] = state['hits'].get(key, 0) + 1
        save_state()
        return state['hits'][key]

def make_handler(role):
    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            orig = self.headers.get('Origin')
            full = self.path
            p = full.split('?')[0]
            q = ('?' + full.split('?', 1)[1]) if '?' in full else ''
            pA, pB, pC, pD = ports['A'], ports['B'], ports['C'], ports['D']
            originA = 'http://127.0.0.1:%d' % pA

            if role == 'A' and p.startswith('/page/'):
                case = p.split('/')[2]
                cred_attr = 'use-credentials' if case.startswith('cred_') else 'anonymous'

                def u(kind):
                    ext = EXT_OF[kind]
                    if case in ('bc_b_missing', 'cred_bc_b_star', 'cred_bc_b_no_acac', 'cred_bc_b_ok', 'preload_retry'):
                        return 'http://127.0.0.1:%d/s/%s/%s.%s%s' % (pB, case, kind, ext, q)
                    return 'http://127.0.0.1:%d/s/%s/%s.%s%s' % (pA, case, kind, ext, q)

                if case == 'preload_retry':
                    target = u('css')
                    body = (
                        '<!doctype html><meta charset="utf-8"><head><script>'
                        'var R = {}; var printed = false;'
                        'function emit() { if (!printed) { printed = true; console.log("ROW " + JSON.stringify(R)); } }'
                        'function afterPreload(st) {'
                        '  R.preload = st;'
                        '  var l = document.createElement("link");'
                        '  l.rel = "stylesheet"; l.crossOrigin = "anonymous"; l.href = "%s";'
                        '  l.onload = function() { R.retry = "ok"; emit(); };'
                        '  l.onerror = function() { R.retry = "err"; emit(); };'
                        '  document.head.appendChild(l);'
                        '}'
                        'setTimeout(emit, 600);'
                        '</script>'
                        '<link rel="preload" as="style" crossorigin="anonymous" href="%s" '
                        'onload="afterPreload(\'ok\')" onerror="afterPreload(\'err\')">'
                        '</head><body></body>' % (target, target)
                    ).encode('utf-8')
                elif case.startswith('cred_'):
                    body = (
                        '<!doctype html><meta charset="utf-8"><head><script>'
                        'var R = {}; var printed = false;'
                        'function emit() { if (!printed) { printed = true; console.log("ROW " + JSON.stringify(R)); } }'
                        'function mark(k, v) { R[k] = v; if (Object.keys(R).length === 3) emit(); }'
                        'setTimeout(emit, 600);'
                        '</script>'
                        '<link rel="stylesheet" crossorigin="%s" href="%s" onload="mark(\'css\',\'ok\')" onerror="mark(\'css\',\'err\')">'
                        '<script crossorigin="%s" src="%s" onload="mark(\'script\',\'ok\')" onerror="mark(\'script\',\'err\')"></script>'
                        '</head><body>'
                        '<img crossorigin="%s" src="%s" onload="mark(\'img\',\'ok\')" onerror="mark(\'img\',\'err\')">'
                        '</body>' % (cred_attr, u('css'), cred_attr, u('script'), cred_attr, u('img'))
                    ).encode('utf-8')
                else:
                    body = (
                        '<!doctype html><meta charset="utf-8"><head><script>'
                        'var R = {}; var printed = false;'
                        'function emit() { if (!printed) { printed = true; console.log("ROW " + JSON.stringify(R)); } }'
                        'function mark(k, v) { R[k] = v; if (Object.keys(R).length === 6) emit(); }'
                        'setTimeout(emit, 600);'
                        '</script>'
                        '<link rel="preload" as="style" crossorigin="anonymous" href="%s" onload="mark(\'preload\',\'ok\')" onerror="mark(\'preload\',\'err\')">'
                        '<link rel="stylesheet" crossorigin="anonymous" href="%s" onload="mark(\'css\',\'ok\')" onerror="mark(\'css\',\'err\')">'
                        '<script crossorigin="anonymous" src="%s" onload="mark(\'script\',\'ok\')" onerror="mark(\'script\',\'err\')"></script>'
                        '<script type="module" src="%s" onload="mark(\'module\',\'ok\')" onerror="mark(\'module\',\'err\')"></script>'
                        '</head><body>'
                        '<img crossorigin="anonymous" src="%s" onload="mark(\'img\',\'ok\')" onerror="mark(\'img\',\'err\')">'
                        '<script>'
                        'new FontFace("tf", "url(\\"%s\\")").load().then('
                        '  function() { mark("font", "ok"); },'
                        '  function() { mark("font", "err"); }'
                        ');'
                        '</script></body>' % (u('preload'), u('css'), u('script'), u('module'), u('img'), u('font'))
                    ).encode('utf-8')
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            parts = p.strip('/').split('/')
            if len(parts) == 3 and parts[0] in ('s', 'h2', 'h3', 'f'):
                stage, case, fname = parts
                ext = fname.split('.')[-1]
                bump('%s:%s:%s:%s%s' % (case, role, stage, fname, q))

                if stage == 's':
                    if case == 'ab_star' and role == 'A':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pB, case, fname, q))
                        self.end_headers()
                        return
                    if case == 'aa2b_star' and role == 'A':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/h2/%s/%s%s' % (pA, case, fname, q))
                        self.end_headers()
                        return
                    if case in ('abc_b_missing', 'abc_b_wrong', 'abc_303_b_missing', 'abc_303_b_star',
                                'aba_b_missing', 'abcd_c_missing', 'abcd_c_fixedA') and role == 'A':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/h2/%s/%s%s' % (pB, case, fname, q))
                        self.end_headers()
                        return
                    if case in ('bc_b_missing', 'preload_retry') and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pC, case, fname, q))
                        self.end_headers()
                        return
                    if case in ('cred_bc_b_star', 'cred_bc_b_no_acac', 'cred_bc_b_ok') and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pC, case, fname, q))
                        if case == 'cred_bc_b_star':
                            self.send_header('Access-Control-Allow-Origin', '*')
                        elif case == 'cred_bc_b_no_acac':
                            self.send_header('Access-Control-Allow-Origin', originA)
                        elif case == 'cred_bc_b_ok':
                            self.send_header('Access-Control-Allow-Origin', originA)
                            self.send_header('Access-Control-Allow-Credentials', 'true')
                        self.end_headers()
                        return
                    if case in ('file_b_star', 'file_b_missing') and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pB, case, fname, q))
                        if case == 'file_b_star':
                            self.send_header('Access-Control-Allow-Origin', '*')
                        self.end_headers()
                        return

                if stage == 'h2':
                    if case == 'aa2b_star' and role == 'A':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pB, case, fname, q))
                        self.end_headers()
                        return
                    if case == 'abc_b_missing' and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pC, case, fname, q))
                        self.end_headers()
                        return
                    if case == 'abc_b_wrong' and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pC, case, fname, q))
                        self.send_header('Access-Control-Allow-Origin', 'http://127.0.0.1:9')
                        self.end_headers()
                        return
                    if case in ('abc_303_b_missing', 'abc_303_b_star') and role == 'B':
                        self.send_response(303)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pC, case, fname, q))
                        if case == 'abc_303_b_star':
                            self.send_header('Access-Control-Allow-Origin', '*')
                        self.end_headers()
                        return
                    if case == 'aba_b_missing' and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pA, case, fname, q))
                        self.end_headers()
                        return
                    if case in ('abcd_c_missing', 'abcd_c_fixedA') and role == 'B':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/h3/%s/%s%s' % (pC, case, fname, q))
                        self.send_header('Access-Control-Allow-Origin', originA)
                        self.end_headers()
                        return

                if stage == 'h3':
                    if case in ('abcd_c_missing', 'abcd_c_fixedA') and role == 'C':
                        self.send_response(302)
                        self.send_header('Location', 'http://127.0.0.1:%d/f/%s/%s%s' % (pD, case, fname, q))
                        if case == 'abcd_c_fixedA':
                            self.send_header('Access-Control-Allow-Origin', originA)
                        self.end_headers()
                        return

                if stage == 'f':
                    mime, data = PAYLOADS[ext]
                    self.send_response(200)
                    self.send_header('Content-Type', mime)
                    self.send_header('Content-Length', str(len(data)))
                    if case.startswith('cred_'):
                        self.send_header('Access-Control-Allow-Origin', orig if orig else 'null')
                        self.send_header('Access-Control-Allow-Credentials', 'true')
                    else:
                        self.send_header('Access-Control-Allow-Origin', '*')
                    self.end_headers()
                    self.wfile.write(data)
                    return

            self.send_response(404)
            self.end_headers()
    return H

srvs = {}
for role in ('D', 'C', 'B', 'A'):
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

"$py" - "$browser" "$ports_file" "$state_file" "$work" <<'PY'
import json, os, subprocess, sys

browser, ports_file, state_file, work = sys.argv[1:5]
ports = json.load(open(ports_file))
pA, pB = ports['A'], ports['B']

def run_browser(url, mode_args):
    cmd = [browser, '--run'] + mode_args + ['--settle-ms=800', url]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=30)
    return proc.returncode, proc.stdout + '\n' + proc.stderr

def parse_prefix(out, prefix):
    for line in out.splitlines():
        idx = line.find(prefix)
        if idx >= 0:
            try:
                return json.loads(line[idx + len(prefix):].strip())
            except Exception:
                pass
    return None

def load_hits():
    if not os.path.exists(state_file):
        return {}
    return json.load(open(state_file)).get('hits', {})

ALL6 = ('preload', 'css', 'script', 'module', 'img', 'font')
CRED3 = ('css', 'script', 'img')

# (case, kinds, expected_status, require_zero_final_hits)
CASES = [
    ('ab_star',           ALL6,  'ok',  False),
    ('aa2b_star',         ALL6,  'ok',  False),
    ('abc_b_missing',     ALL6,  'err', True),
    ('abc_b_wrong',       ALL6,  'err', True),
    ('bc_b_missing',      ALL6,  'err', True),
    ('aba_b_missing',     ALL6,  'err', True),
    ('abc_303_b_missing', ALL6,  'err', True),
    ('abc_303_b_star',    ALL6,  'ok',  False),
    ('abcd_c_missing',    ALL6,  'err', True),
    ('abcd_c_fixedA',     ALL6,  'err', True),
    ('cred_bc_b_star',    CRED3, 'err', True),
    ('cred_bc_b_no_acac', CRED3, 'err', True),
    ('cred_bc_b_ok',      CRED3, 'ok',  False),
]

failures = []

for mode_name, mode_args in (('sync', []), ('async', ['--async'])):
    for case, kinds, want, zero_final in CASES:
        url = 'http://127.0.0.1:%d/page/%s?m=%s' % (pA, case, mode_name)
        rc, out = run_browser(url, mode_args)
        row = parse_prefix(out, 'ROW ')
        if rc != 0 or row is None:
            failures.append('%s/%s: rc=%d row=%r' % (mode_name, case, rc, row))
            continue
        for k in kinds:
            exp = 'err' if (k == 'module' and want == 'ok') else want
            if row.get(k) != exp:
                failures.append('%s/%s/%s: got=%r want=%r' % (mode_name, case, k, row.get(k), exp))
        if zero_final:
            hits = load_hits()
            bad = {k: v for k, v in hits.items() if k.startswith(case + ':') and ':f:' in k and ('?m=' + mode_name) in k}
            if bad:
                failures.append('%s/%s: downstream final hit(s) %r' % (mode_name, case, bad))

    # Preload rejection followed by page retry must not hit downstream origin C.
    url = 'http://127.0.0.1:%d/page/preload_retry?m=%s' % (pA, mode_name)
    rc, out = run_browser(url, mode_args)
    row = parse_prefix(out, 'ROW ')
    if rc != 0 or row != {'preload': 'err', 'retry': 'err'}:
        failures.append('%s/preload_retry: rc=%d row=%r' % (mode_name, rc, row))
    hits = load_hits()
    bad = {k: v for k, v in hits.items() if k.startswith('preload_retry:') and ':f:' in k and ('?m=' + mode_name) in k}
    if bad:
        failures.append('%s/preload_retry: downstream hit(s) %r' % (mode_name, bad))

    # file: page <img crossorigin> B -> B2.
    for fc, want, zero_final in (('file_b_star', 'ok', False), ('file_b_missing', 'err', True)):
        html_path = os.path.join(work, '%s_%s.html' % (fc, mode_name))
        with open(html_path, 'w') as hf:
            hf.write(
                '<!doctype html><meta charset="utf-8"><body><script>'
                'var done = false;'
                'function emit(v) { if (!done) { done = true; console.log("ROW " + JSON.stringify({img: v})); } }'
                'setTimeout(function() { emit("timeout"); }, 600);'
                '</script>'
                '<img crossorigin="anonymous" src="http://127.0.0.1:%d/s/%s/img.png?m=%s" '
                'onload="emit(\'ok\')" onerror="emit(\'err\')">'
                '</body>' % (pB, fc, mode_name)
            )
        rc, out = run_browser('file://' + html_path, mode_args)
        row = parse_prefix(out, 'ROW ')
        if rc != 0 or row != {'img': want}:
            failures.append('%s/%s: rc=%d row=%r want=%r' % (mode_name, fc, rc, row, want))
        if zero_final:
            hits = load_hits()
            bad = {k: v for k, v in hits.items() if k.startswith(fc + ':') and ':f:' in k and ('?m=' + mode_name) in k}
            if bad:
                failures.append('%s/%s: downstream hit(s) %r' % (mode_name, fc, bad))

if failures:
    for f in failures:
        print('FAIL:', f)
    print('browser-cors-redirect-hop-host-test: FAIL')
    sys.exit(1)

print('browser-cors-redirect-hop-host-test: PASS')
PY
