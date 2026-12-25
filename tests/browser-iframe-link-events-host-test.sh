#!/bin/sh
# Checks that stylesheet <link> elements inserted by a parent script into a
# same-origin iframe document fire load/error events in arrival order, that
# parent document links still fire once, and that removing an iframe while
# a stylesheet is in flight does not crash.
# Last line: browser-iframe-link-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-iframe-link-events-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-iframe-link-events.XXXXXX") || exit 1
fi
name=browser-iframe-link-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading, time

HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<link id="pl" rel="stylesheet" href="/parent.css" onload="window.PCOUNT=(window.PCOUNT||0)+1">
<script>
window.onload = async function() {
  var lf = document.createElement('iframe');
  document.body.append(lf);
  await new Promise(function(r) { lf.onload = r; lf.src = '/frame.html'; });
  var ld = lf.contentDocument;

  var ok = await new Promise(function(r) {
    var l = ld.createElement('link');
    l.rel = 'stylesheet'; l.href = '/ok.css';
    l.onload = function() { r('load'); };
    l.onerror = function() { r('error'); };
    ld.head.append(l);
    setTimeout(function() { r('none'); }, 1500);
  });

  var miss = await new Promise(function(r) {
    var l = ld.createElement('link');
    l.rel = 'stylesheet'; l.href = '/missing.css';
    l.onload = function() { r('load'); };
    l.onerror = function() { r('error'); };
    ld.head.append(l);
    setTimeout(function() { r('none'); }, 1500);
  });

  var order = [];
  await new Promise(function(r) {
    var l1 = ld.createElement('link');
    l1.rel = 'stylesheet'; l1.href = '/slow.css';
    l1.onload = function() { order.push('slow'); if (order.length === 2) r(); };
    var l2 = ld.createElement('link');
    l2.rel = 'stylesheet'; l2.href = '/fast.css';
    l2.onload = function() { order.push('fast'); if (order.length === 2) r(); };
    ld.head.append(l1);
    ld.head.append(l2);
    setTimeout(r, 2000);
  });

  var lf2 = document.createElement('iframe');
  document.body.append(lf2);
  await new Promise(function(r) { lf2.onload = r; lf2.src = '/frame.html'; });
  var l3 = lf2.contentDocument.createElement('link');
  l3.rel = 'stylesheet'; l3.href = '/detach.css';
  lf2.contentDocument.head.append(l3);
  lf2.remove();
  await new Promise(function(r) { setTimeout(r, 250); });

  var nonCss = await new Promise(function(r) {
    var l = ld.createElement('link');
    l.rel = 'icon'; l.href = '/ok.css';
    l.onload = function() { r('load'); };
    l.onerror = function() { r('error'); };
    ld.head.append(l);
    setTimeout(function() { r('none'); }, 200);
  });

  var disconn = await new Promise(function(r) {
    var l = ld.createElement('link');
    l.rel = 'stylesheet'; l.href = '/ok.css';
    l.onload = function() { r('load'); };
    l.onerror = function() { r('error'); };
    setTimeout(function() { r('none'); }, 200);
  });

  var mutated = await new Promise(function(r) {
    var l = ld.createElement('link');
    l.rel = 'alternate'; l.href = '/mut.css';
    l.onload = function() { r('load'); };
    l.onerror = function() { r('error'); };
    ld.head.append(l);
    setTimeout(function() { l.rel = 'stylesheet'; }, 50);
    setTimeout(function() { r('none'); }, 1000);
  });

  console.log('RES ok=' + ok + ' miss=' + miss + ' order=' + order.join(',') +
    ' nonCss=' + nonCss + ' disconn=' + disconn + ' mutated=' + mutated +
    ' pcount=' + (window.PCOUNT || 0));
};
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        if p == '/':
            code, ct, body = 200, 'text/html', HTML
        elif p == '/frame.html':
            code, ct, body = 200, 'text/html', b'<!DOCTYPE html><head></head><body></body>'
        elif p in ('/parent.css', '/ok.css', '/fast.css', '/mut.css'):
            code, ct, body = 200, 'text/css', b'body{color:green}'
        elif p == '/slow.css':
            time.sleep(0.15)
            code, ct, body = 200, 'text/css', b'body{color:blue}'
        elif p == '/detach.css':
            time.sleep(0.12)
            code, ct, body = 200, 'text/css', b'body{color:red}'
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
r = subprocess.run(
    [sys.argv[1], '--run', '--async', '--settle-ms=6000', 'http://127.0.0.1:%d/' % srv.server_port],
    capture_output=True, text=True, errors='replace', timeout=30
)
out = r.stdout + r.stderr
want = 'RES ok=load miss=error order=fast,slow nonCss=none disconn=none mutated=load pcount=1'
if r.returncode != 0 or want not in out:
    print('WANT: ' + want)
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
