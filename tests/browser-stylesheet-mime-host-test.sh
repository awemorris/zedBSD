#!/bin/sh
# Checks Content-Type MIME type extraction for external stylesheets, including
# comma-separated values, invalid trailing values, quoted commas, wildcard,
# and multiple Content-Type header lines, plus dynamic link insertion.
# Last line: browser-stylesheet-mime-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-stylesheet-mime-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-stylesheet-mime}
name=browser-stylesheet-mime-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

CASES = [
    ('c1', ['text/plain, text/css'], True),
    ('c2', ['text/css, text/plain'], False),
    ('c3', ['text/css;charset=utf-8, '], True),
    ('c4', ['TEXT/CSS'], True),
    ('c5', ['text/plain'], False),
    ('c6', [], True),
    ('c7', ['text/css, x'], True),
    ('c8', ['"text/css"'], False),
    ('c9', ['text/css; param="a, text/plain"'], True),
    ('c10', ['text/css, */*'], True),
    ('c11', ['text/plain', 'text/css'], True),
    ('c12', ['text/css', 'x'], True),
]

links = ''.join('<link rel=stylesheet href=/%s.css>' % c[0] for c in CASES)
divs = ''.join('<div id=%s></div>' % c[0] for c in CASES)
expected = ','.join('%s:%s' % (c[0], '1' if c[2] else '0') for c in CASES)

HTML = ('''<!DOCTYPE html><meta charset="utf-8">
''' + links + divs + '''<div id="dyn"></div>
<script>
window.onload = function() {
  var names = [''' + ','.join('"%s"' % c[0] for c in CASES) + '''];
  var out = names.map(function(n) {
    return n + ':' + (getComputedStyle(document.getElementById(n)).width === '11px' ? '1' : '0');
  }).join(',');
  console.log('STATIC=' + out);
  var l = document.createElement('link');
  l.rel = 'stylesheet';
  l.href = '/dyn.css';
  l.onload = function() {
    console.log('DYN=' + (getComputedStyle(document.getElementById('dyn')).width === '17px' ? '1' : '0'));
  };
  l.onerror = function() { console.log('DYN=err'); };
  document.head.append(l);
};
</script>''').encode('utf-8')

MAP = {('/%s.css' % c[0]): (c[1], ('#%s{width:11px}' % c[0]).encode('utf-8')) for c in CASES}
MAP['/dyn.css'] = (['text/plain, text/css'], b'#dyn{width:17px}')

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        if p == '/':
            code, cts, body = 200, ['text/html'], HTML
        elif p in MAP:
            code, (cts, body) = 200, MAP[p]
        else:
            code, cts, body = 404, ['text/plain'], b''
        self.send_response(code)
        for ct in cts:
            self.send_header('Content-Type', ct)
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
# With the loader, and with each sheet read at once.
for mode in (['--async'], []):
    r = subprocess.run(
        [sys.argv[1], '--run'] + mode + ['--settle-ms=4000', 'http://127.0.0.1:%d/' % srv.server_port],
        capture_output=True, text=True, errors='replace', timeout=30
    )
    out = r.stdout + r.stderr
    if r.returncode != 0 or ('STATIC=' + expected) not in out or 'DYN=1' not in out:
        print('MODE', mode)
        print('WANT STATIC=' + expected)
        print(out)
        sys.exit(1)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
