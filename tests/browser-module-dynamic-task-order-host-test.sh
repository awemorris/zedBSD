#!/bin/sh
# Checks that dynamically appended module scripts run in a separate task
# (without changing classic script order), that document.write inside them is
# ignored, that load never stalls across error/removal/navigation/stop cases,
# and that both --settle-ms=0 and --threads work.
# Last line: browser-module-dynamic-task-order-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-module-dynamic-task-order-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-module-dynamic-task-order-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-mod-order.XXXXXX") || exit 1
	trap 'rm -rf "$work"' EXIT
fi

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

ORDER_HTML = b'''<!DOCTYPE html><meta charset="utf-8"><pre id="out"></pre>
<script>
globalThis.log = function (msg) { console.log('EV:' + msg); };
document.addEventListener('readystatechange', function () { log('readystatechange:' + document.readyState); });
document.addEventListener('DOMContentLoaded', function () { log('DOMContentLoaded:' + document.readyState); });
window.addEventListener('load', function () { log('load:' + document.readyState); });

log('inline1:start:' + document.readyState);
var c = document.createElement('script');
c.textContent = 'log("dyn-classic:" + document.readyState);';
document.head.appendChild(c);

var m = document.createElement('script');
m.type = 'module';
m.textContent = [
  'log("dyn-mod:run:" + document.readyState);',
  'document.write("<span id=from-mod>X</span>");',
  'log("dyn-mod:after-write:has-span=" + !!document.getElementById("from-mod") + ":has-out=" + !!document.getElementById("out"));'
].join('\\n');
document.head.appendChild(m);
log('inline1:after-append:' + document.readyState);
document.write('<script>log("doc-write-script:" + document.readyState);<\\/script>');
Promise.resolve().then(function () { log('inline1:microtask:' + document.readyState); });
log('inline1:end:' + document.readyState);
</script>
<script>log('inline2:' + document.readyState);</script>
<script type="module">log('parser-mod:' + document.readyState);</script>
'''

EXPECTED_ORDER = [
    'EV:inline1:start:loading',
    'EV:dyn-classic:loading',
    'EV:inline1:after-append:loading',
    'EV:doc-write-script:loading',
    'EV:inline1:end:loading',
    'EV:inline1:microtask:loading',
    'EV:inline2:loading',
    'EV:readystatechange:interactive',
    'EV:parser-mod:interactive',
    'EV:DOMContentLoaded:interactive',
    'EV:dyn-mod:run:interactive',
    'EV:dyn-mod:after-write:has-span=false:has-out=true',
    'EV:readystatechange:complete',
    'EV:load:complete',
]

FETCH_FAIL_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
window.addEventListener('load', function () { console.log('LOAD:fetch-fail'); });
var s1 = document.createElement('script');
s1.type = 'module';
s1.src = '/missing.js';
s1.onerror = function () { console.log('ERR:ext'); };
document.head.appendChild(s1);
var s2 = document.createElement('script');
s2.type = 'module';
s2.textContent = 'import "/missing2.js";';
s2.onerror = function () { console.log('ERR:inline'); };
document.head.appendChild(s2);
</script>'''

SYNTAX_ERR_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
window.addEventListener('load', function () { console.log('LOAD:syntax-err'); });
var s = document.createElement('script');
s.type = 'module';
s.textContent = 'let 1 = ;';
document.head.appendChild(s);
</script>'''

RUNTIME_ERR_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
window.addEventListener('load', function () { console.log('LOAD:runtime-err'); });
var s = document.createElement('script');
s.type = 'module';
s.textContent = 'throw new Error("boom");';
document.head.appendChild(s);
</script>'''

REMOVED_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
window.addEventListener('load', function () { console.log('LOAD:removed'); });
var s = document.createElement('script');
s.type = 'module';
s.textContent = 'console.log("RAN:removed");';
document.head.appendChild(s);
s.remove();
</script>'''

NAV_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
var s = document.createElement('script');
s.type = 'module';
s.textContent = 'location.href = "/nav-target";';
document.head.appendChild(s);
</script>'''

NAV_TARGET_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
window.addEventListener('load', function () { console.log('LOAD:nav-target'); });
</script>'''

STOP_HTML = b'''<!DOCTYPE html><meta charset="utf-8">
<script>
var s = document.createElement('script');
s.type = 'module';
s.textContent = 'console.log("MOD:stop");';
document.head.appendChild(s);
window.stop();
console.log('STOPPED:' + document.readyState);
</script>'''

PAGES = {
    '/order': ORDER_HTML,
    '/fetch-fail': FETCH_FAIL_HTML,
    '/syntax-err': SYNTAX_ERR_HTML,
    '/runtime-err': RUNTIME_ERR_HTML,
    '/removed': REMOVED_HTML,
    '/nav': NAV_HTML,
    '/nav-target': NAV_TARGET_HTML,
    '/stop': STOP_HTML,
}

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        p = self.path.split('?')[0]
        if p in PAGES:
            body = PAGES[p]
            self.send_response(200)
            self.send_header('Content-Type', 'text/html')
            self.send_header('Cache-Control', 'no-store')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Content-Length', '0')
            self.end_headers()
    def log_message(self, *a):
        pass

srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=srv.serve_forever, daemon=True).start()
base = 'http://127.0.0.1:%d' % srv.server_port
browser = sys.argv[1]
bad = 0

def run_case(label, extra, path):
    cmd = [browser, '--run'] + extra + [base + path]
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', timeout=20)
    return r.returncode, r.stdout + r.stderr

for label, extra in [
    ('order-1t-500', ['--settle-ms=500']),
    ('order-1t-0', ['--settle-ms=0']),
    ('order-mt-500', ['--threads', '--settle-ms=500']),
    ('order-mt-0', ['--threads', '--settle-ms=0']),
]:
    rc, out = run_case(label, extra, '/order')
    evs = [line.strip() for line in out.splitlines() if line.strip().startswith('EV:')]
    if rc != 0 or evs != EXPECTED_ORDER:
        print('FAIL ' + label)
        print('  got:', evs)
        print('  want:', EXPECTED_ORDER)
        bad += 1
    else:
        print('PASS ' + label)

for label, path, extra, required in [
    ('fetch-fail', '/fetch-fail', ['--settle-ms=500'], ['ERR:ext', 'ERR:inline', 'LOAD:fetch-fail']),
    ('fetch-fail-mt', '/fetch-fail', ['--threads', '--settle-ms=500'], ['ERR:ext', 'ERR:inline', 'LOAD:fetch-fail']),
    ('syntax-err', '/syntax-err', ['--settle-ms=0'], ['LOAD:syntax-err']),
    ('runtime-err', '/runtime-err', ['--settle-ms=0'], ['LOAD:runtime-err']),
    ('removed', '/removed', ['--settle-ms=0'], ['RAN:removed', 'LOAD:removed']),
    ('removed-mt', '/removed', ['--threads', '--settle-ms=0'], ['RAN:removed', 'LOAD:removed']),
    ('nav', '/nav', ['--follow=2', '--settle-ms=500'], ['LOAD:nav-target']),
    ('stop', '/stop', ['--settle-ms=0'], ['STOPPED:complete']),
    ('stop-mt', '/stop', ['--threads', '--settle-ms=0'], ['STOPPED:complete']),
]:
    rc, out = run_case(label, extra, path)
    missing = [tok for tok in required if tok not in out]
    if rc != 0 or missing:
        print('FAIL ' + label + ' missing=' + str(missing))
        print(out)
        bad += 1
    else:
        print('PASS ' + label)

srv.shutdown()
sys.exit(1 if bad else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
