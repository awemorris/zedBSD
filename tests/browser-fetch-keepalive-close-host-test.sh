#!/bin/sh
# Checks on the Linux host that fetch() keepalive requests survive the end of
# what made them besides a page: a worker that closes itself or is terminated,
# and a view that closes (the program ending), with a delayed 307 redirect, a
# cross-origin preflight and POST, and a same-origin iframe's and a
# cross-origin iframe's requests; that ordinary fetch() is cancelled at the
# close; and that the program's end waits about a second for them at the most.
# Each case runs with the page in the program's calls and with the view's own
# threads, the workers' cases with the own threads alone.
# Last line: browser-fetch-keepalive-close-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fetch-keepalive-close-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fetch-keepalive-close}
name=browser-fetch-keepalive-close-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, os, subprocess, sys, threading, time

browser = sys.argv[1]
events = []
lock = threading.Lock()

def has_event(tag, method, path, body=None):
    with lock:
        for t, m, p, b in events:
            if t == tag and m == method and p == path and (body is None or b == body):
                return True
    return False

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    tag = 'main'
    def log_message(self, *args):
        pass
    def record(self, method, body):
        with lock:
            events.append((self.tag, method, self.path, body))
    def do_GET(self):
        page = PAGES.get((self.tag, self.path))
        if page is None:
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        kind, text = page
        body = text.encode()
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def cors(self):
        self.send_header('Access-Control-Allow-Origin', self.headers.get('Origin', '*'))
        self.send_header('Access-Control-Allow-Credentials', 'true')
    def do_OPTIONS(self):
        self.record('OPTIONS', b'')
        time.sleep(0.2)
        self.send_response(204)
        self.cors()
        self.send_header('Access-Control-Allow-Methods', 'POST, OPTIONS')
        self.send_header('Access-Control-Allow-Headers', 'content-type')
        self.send_header('Content-Length', '0')
        self.end_headers()
    def do_POST(self):
        n = int(self.headers.get('Content-Length', '0'))
        body = self.rfile.read(n) if n > 0 else b''
        self.record('POST', body)
        if self.path == '/hang':
            time.sleep(8)
        if self.path.startswith('/r'):
            time.sleep(0.3)
            self.send_response(307)
            self.send_header('Location', '/done' + self.path[2:])
            self.cors()
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        self.send_response(200)
        self.cors()
        self.send_header('Content-Length', '2')
        self.end_headers()
        self.wfile.write(b'ok')

class OtherHandler(Handler):
    tag = 'other'

class Server(http.server.ThreadingHTTPServer):
    # A client that closes early is no error of the test.
    def handle_error(self, request, client_address):
        pass

s1 = Server(('127.0.0.1', 0), Handler)
s2 = Server(('127.0.0.1', 0), OtherHandler)
threading.Thread(target=s1.serve_forever, daemon=True).start()
threading.Thread(target=s2.serve_forever, daemon=True).start()
HOME = 'http://127.0.0.1:%d' % s1.server_address[1]
OTHER = 'http://127.0.0.1:%d' % s2.server_address[1]

def html(script):
    return ('text/html; charset=utf-8', '<!DOCTYPE html><meta charset="utf-8">' + script)

def js(text):
    return ('text/javascript', text)

PAGES = {
    # A worker that asks and closes itself at once, and one terminated once it has asked.
    ('main', '/worker-close'): html('''<script>
var code = "fetch('%s/r-close', { method: 'POST', body: 'wc', keepalive: true });" +
    "fetch('%s/r-close-no', { method: 'POST', body: 'wn' }); postMessage('asked'); self.close();";
var w = new Worker(URL.createObjectURL(new Blob([code], { type: 'text/javascript' })));
w.onmessage = function () { setTimeout(function () { console.log('GOT done = yes'); }, 1500); };
</script>''' % (HOME, HOME)),
    ('main', '/worker-term'): html('''<script>
var code = "fetch('%s/r-term', { method: 'POST', body: 'wt', keepalive: true }); postMessage('asked');";
var w = new Worker(URL.createObjectURL(new Blob([code], { type: 'text/javascript' })));
w.onmessage = function () { w.terminate(); setTimeout(function () { console.log('GOT done = yes'); }, 1500); };
</script>''' % HOME),
    # The view closes: the pagehide of the page and of its frames ask as the program ends.
    ('main', '/close'): html('''<iframe src="/close-child"></iframe><iframe src="%s/close-cross"></iframe><script>
window.addEventListener('pagehide', function () {
  fetch('/r-view', { method: 'POST', body: 'v', keepalive: true });
  fetch('%s/r-cors', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"v":1}', keepalive: true });
  fetch('/r-view-no', { method: 'POST', body: 'n' });
});
setTimeout(function () { console.log('GOT done = yes'); }, 800);
</script>''' % (OTHER, OTHER)),
    ('main', '/close-child'): html('''<script>
window.addEventListener('pagehide', function () {
  fetch('/r-frame', { method: 'POST', body: 'f', keepalive: true });
});
</script>'''),
    ('other', '/close-cross'): html('''<script>
window.addEventListener('pagehide', function () {
  fetch('/r-cross', { method: 'POST', body: 'x', keepalive: true });
});
</script>'''),
    # A request that does not answer for long: the program ends after about a second.
    ('main', '/hang-page'): html('''<script>
window.addEventListener('pagehide', function () {
  fetch('/hang', { method: 'POST', body: 'h', keepalive: true });
});
console.log('GOT done = yes');
</script>'''),
}

def run_browser(path, extra):
    started = time.monotonic()
    env = dict(os.environ, BROWSER_WORKER='1')
    run = subprocess.run([browser, '--run', '--settle-ms=4000'] + extra + [HOME + path], env=env,
                         capture_output=True, text=True, errors='replace', timeout=45)
    taken = time.monotonic() - started
    got = {}
    for text in (run.stdout + '\n' + run.stderr).splitlines():
        at = text.find('GOT ')
        if at >= 0:
            key, _, value = text[at + 4:].partition(' = ')
            got[key] = value.strip()
    return run.returncode, got, taken

failed = 0
passed = 0
def check(label, ok, detail=''):
    global failed, passed
    if ok:
        passed += 1
        print('PASS %s' % label)
    else:
        failed += 1
        print('FAIL %s%s' % (label, (' (' + detail + ')') if detail else ''))

for mode, extra in [('sync', ['--async']), ('threads', ['--threads'])]:
    # 1 and 2. Workers, which only a view of its own threads runs.
    if mode == 'threads':
        # 1. A worker that closes itself: the redirect is followed, the ordinary fetch is not.
        events.clear()
        rc, got, taken = run_browser('/worker-close', extra)
        check(mode + '-worker-close-rc', rc == 0 and got.get('done') == 'yes', 'rc=%s got=%s' % (rc, got))
        check(mode + '-worker-close', has_event('main', 'POST', '/done-close', body=b'wc'))
        check(mode + '-worker-close-nokeep', not has_event('main', 'POST', '/done-close-no'))

        # 2. A worker terminated by its page.
        events.clear()
        rc, got, taken = run_browser('/worker-term', extra)
        check(mode + '-worker-term-rc', rc == 0 and got.get('done') == 'yes', 'rc=%s got=%s' % (rc, got))
        check(mode + '-worker-term', has_event('main', 'POST', '/done-term', body=b'wt'))

    # 3. The view closes: redirect, preflight and POST, the frames' redirects; the ordinary fetch is cancelled.
    events.clear()
    rc, got, taken = run_browser('/close', extra)
    check(mode + '-close-rc', rc == 0 and got.get('done') == 'yes', 'rc=%s got=%s' % (rc, got))
    check(mode + '-close-redirect', has_event('main', 'POST', '/done-view', body=b'v'))
    check(mode + '-close-preflight', has_event('other', 'OPTIONS', '/r-cors'))
    check(mode + '-close-cors-post', has_event('other', 'POST', '/done-cors', body=b'{"v":1}'))
    check(mode + '-close-frame', has_event('main', 'POST', '/done-frame', body=b'f'))
    check(mode + '-close-cross-frame', has_event('other', 'POST', '/done-cross', body=b'x'))
    check(mode + '-close-nokeep', not has_event('main', 'POST', '/done-view-no'))

    # 4. A request that does not answer does not hold the program's end.
    events.clear()
    rc, got, taken = run_browser('/hang-page', extra)
    check(mode + '-hang-rc', rc == 0 and got.get('done') == 'yes', 'rc=%s got=%s' % (rc, got))
    check(mode + '-hang-sent', has_event('main', 'POST', '/hang', body=b'h'))
    check(mode + '-hang-bounded', taken < 5.0, 'taken=%.2f' % taken)

print('SUMMARY: %d passed, %d failed' % (passed, failed))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
