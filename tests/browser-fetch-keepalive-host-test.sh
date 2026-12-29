#!/bin/sh
# Checks on the Linux host that fetch() keepalive requests survive page and
# same-agent frame teardown while ordinary fetch() and XMLHttpRequest do not:
# no-store page navigation (plain POST, delayed 307 redirect with SameSite
# Strict cookie, delayed cross-origin CORS preflight and POST, same-origin to
# cross-origin redirect triggering a preflight, and navigator.sendBeacon),
# same-origin iframe removal and navigation, opaque-origin sandboxed iframe,
# back-forward cache eviction on response-size overflow, streaming response
# cutoff at response headers, explicit AbortSignal cancellation, Request
# keepalive inheritance and cloning, ReadableStream rejection (both direct and
# from a source Request without corrupting the in-flight byte budget), and the
# 64 KiB body limit shared with navigator.sendBeacon.
# Last line: browser-fetch-keepalive-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fetch-keepalive-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fetch-keepalive}
name=browser-fetch-keepalive-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading, time

browser = sys.argv[1]
events = []
lock = threading.Lock()

def record(tag, method, path, headers, body):
    with lock:
        events.append((tag, method, path, dict(headers), body))

def has_event(tag, method, path, body=None, cookie=None, origin=None):
    with lock:
        for t, m, p, h, b in events:
            if t != tag or m != method or p != path:
                continue
            if body is not None and b != body:
                continue
            if cookie is not None and h.get('Cookie') != cookie:
                continue
            if origin is not None and h.get('Origin') != origin:
                continue
            return True
    return False

class MainHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def do_GET(self):
        pages = {
            '/keep': (KEEP_HTML, True, True),
            '/next': (NEXT_HTML, True, False),
            '/iframe-host': (IFRAME_HOST_HTML, False, True),
            '/iframe-child': (IFRAME_CHILD_HTML, False, False),
            '/ifnav-host': (IFNAV_HOST_HTML, False, False),
            '/ifnav-child1': (IFNAV_CHILD1_HTML, False, False),
            '/ifnav-child2': (IFNAV_CHILD2_HTML, False, False),
            '/opaque-host': (OPAQUE_HOST_HTML, False, False),
            '/bf-host': (BF_HOST_HTML, False, False),
            '/drip-host': (DRIP_HOST_HTML, True, False),
            '/abort-host': (ABORT_HOST_HTML, False, False),
            '/api': (API_HTML, False, False),
        }
        if self.path in pages:
            html, no_store, set_cookie = pages[self.path]
            body = html.encode()
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            if no_store:
                self.send_header('Cache-Control', 'no-store')
            if set_cookie:
                self.send_header('Set-Cookie', 'k=strictval; Path=/; SameSite=Strict')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/huge':
            time.sleep(0.15)
            body = b'H' * 1100000
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()

    def do_POST(self):
        n = int(self.headers.get('Content-Length', '0'))
        body = self.rfile.read(n) if n > 0 else b''
        record('main', 'POST', self.path, self.headers, body)
        if self.path in ('/b', '/nokeep', '/xhr-nokeep', '/beacon-b', '/if-keep', '/if-no', '/ifn-keep', '/ifn-no', '/bf-keep', '/bf-no', '/abort-keep'):
            time.sleep(0.35)
            self.send_response(307)
            self.send_header('Location', self.path + '2')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/to-other':
            time.sleep(0.25)
            self.send_response(307)
            self.send_header('Location', OTHER + '/from-same')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/slow':
            time.sleep(0.35)
            self.send_response(200)
            self.send_header('Content-Length', '2')
            self.end_headers()
            self.wfile.write(b'ok')
        elif self.path == '/drip-post':
            time.sleep(0.25)
            self.send_response(200)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Transfer-Encoding', 'chunked')
            self.end_headers()
            try:
                self.wfile.write(b'4\r\nhead\r\n')
                self.wfile.flush()
                for _ in range(30):
                    time.sleep(0.1)
                    self.wfile.write(b'4\r\nmore\r\n')
                    self.wfile.flush()
            except Exception:
                record('main', 'DRIP_CLOSED', self.path, {}, b'')
        else:
            self.send_response(200)
            self.send_header('Content-Length', '2')
            self.end_headers()
            self.wfile.write(b'ok')

class OtherHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def do_OPTIONS(self):
        record('other', 'OPTIONS', self.path, self.headers, b'')
        time.sleep(0.3)
        origin = self.headers.get('Origin', '*')
        self.send_response(204)
        self.send_header('Access-Control-Allow-Origin', origin)
        self.send_header('Access-Control-Allow-Methods', 'POST, OPTIONS')
        self.send_header('Access-Control-Allow-Headers', 'content-type')
        self.send_header('Access-Control-Allow-Credentials', 'true')
        self.send_header('Content-Length', '0')
        self.end_headers()
    def do_POST(self):
        n = int(self.headers.get('Content-Length', '0'))
        body = self.rfile.read(n) if n > 0 else b''
        record('other', 'POST', self.path, self.headers, body)
        origin = self.headers.get('Origin', '*')
        self.send_response(200)
        self.send_header('Access-Control-Allow-Origin', origin)
        self.send_header('Access-Control-Allow-Credentials', 'true')
        self.send_header('Content-Length', '2')
        self.end_headers()
        self.wfile.write(b'ok')

class Server(http.server.ThreadingHTTPServer):
    # A client that closes early is no error of the test.
    def handle_error(self, request, client_address):
        pass

s1 = Server(('127.0.0.1', 0), MainHandler)
s2 = Server(('127.0.0.1', 0), OtherHandler)
threading.Thread(target=s1.serve_forever, daemon=True).start()
threading.Thread(target=s2.serve_forever, daemon=True).start()
HOME = 'http://127.0.0.1:%d' % s1.server_address[1]
OTHER = 'http://127.0.0.1:%d' % s2.server_address[1]

KEEP_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
window.addEventListener('pagehide', function () {
  fetch('/a', { method: 'POST', body: 'a', keepalive: true });
  fetch('/b', { method: 'POST', body: 'b', keepalive: true });
  fetch('%s/c', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"c":1}', keepalive: true });
  fetch('/to-other', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{"r":1}', keepalive: true });
  navigator.sendBeacon('/beacon-b', 'sb');
  fetch('/nokeep', { method: 'POST', body: 'n' });
  var x = new XMLHttpRequest(); x.open('POST', '/xhr-nokeep'); x.send('x');
});
setTimeout(function () { location.href = '/next'; }, 80);
</script>''' % OTHER

NEXT_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
setTimeout(function () { console.log('GOT next = done'); }, 1500);
</script>'''

IFRAME_HOST_HTML = '''<!DOCTYPE html><meta charset="utf-8">
<iframe id="f" src="/iframe-child"></iframe>
<script>
window.addEventListener('message', function (e) {
  if (e.data === 'started') {
    document.getElementById('f').remove();
    setTimeout(function () { console.log('GOT iframe = done'); }, 1200);
  }
});
</script>'''

IFRAME_CHILD_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
fetch('/if-keep', { method: 'POST', body: 'ik', keepalive: true });
fetch('/if-no', { method: 'POST', body: 'in' });
parent.postMessage('started', '*');
</script>'''

IFNAV_HOST_HTML = '''<!DOCTYPE html><meta charset="utf-8">
<iframe id="f" src="/ifnav-child1"></iframe>
<script>
window.addEventListener('message', function (e) {
  if (e.data === 'child1') {
    document.getElementById('f').src = '/ifnav-child2';
  } else if (e.data === 'child2') {
    setTimeout(function () { console.log('GOT ifnav = done'); }, 1200);
  }
});
</script>'''

IFNAV_CHILD1_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
fetch('/ifn-keep', { method: 'POST', body: 'nk', keepalive: true });
fetch('/ifn-no', { method: 'POST', body: 'nn' });
parent.postMessage('child1', '*');
</script>'''

IFNAV_CHILD2_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
parent.postMessage('child2', '*');
</script>'''

OPAQUE_HOST_HTML = '''<!DOCTYPE html><meta charset="utf-8">
<iframe id="f" sandbox="allow-scripts" srcdoc="<script>
fetch('%s/opaque-so', { method: 'POST', mode: 'same-origin', body: '1', keepalive: true }).then(
  function () { parent.postMessage('so:ok', '*'); },
  function (e) { parent.postMessage('so:' + e.name, '*'); }
);
fetch('%s/opaque-c', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: 'op', keepalive: true });
parent.postMessage('op-started', '*');
</script>"></iframe>
<script>
window.addEventListener('message', function (e) {
  if (typeof e.data === 'string' && e.data.indexOf('so:') === 0) {
    console.log('GOT opaque-so = ' + e.data.slice(3));
  } else if (e.data === 'op-started') {
    setTimeout(function () {
      document.getElementById('f').remove();
      setTimeout(function () { console.log('GOT opaque = done'); }, 1200);
    }, 50);
  }
});
</script>''' % (HOME, OTHER)

BF_HOST_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
window.addEventListener('pagehide', function () {
  fetch('/huge');
  fetch('/bf-keep', { method: 'POST', body: 'bk', keepalive: true });
  fetch('/bf-no', { method: 'POST', body: 'bn' });
});
setTimeout(function () { location.href = '/next'; }, 80);
</script>'''

DRIP_HOST_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
window.addEventListener('pagehide', function () {
  fetch('/drip-post', { method: 'POST', body: 'd', keepalive: true });
});
setTimeout(function () { location.href = '/next'; }, 80);
</script>'''

ABORT_HOST_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
var ac = new AbortController();
fetch('/abort-keep', { method: 'POST', body: 'ab', keepalive: true, signal: ac.signal }).then(
  function () { console.log('GOT abort = resolved'); },
  function (e) { console.log('GOT abort = ' + (e && e.name)); }
);
setTimeout(function () { ac.abort(); }, 50);
setTimeout(function () { console.log('GOT abort-done = yes'); }, 1000);
</script>'''

API_HTML = '''<!DOCTYPE html><meta charset="utf-8"><script>
(async function () {
  function report(k, v) { console.log('GOT ' + k + ' = ' + v); }
  // Request keepalive property, inheritance, clone, and override.
  var rDef = new Request('/a');
  var rKeep = new Request('/a', { keepalive: true });
  report('default', rDef.keepalive);
  report('init-true', rKeep.keepalive);
  report('copy', new Request(rKeep).keepalive);
  report('clone', rKeep.clone().keepalive);
  report('override-false', new Request(rKeep, { keepalive: false }).keepalive);

  // Direct ReadableStream with keepalive throws TypeError.
  try {
    new Request('/a', { method: 'POST', body: new ReadableStream(), duplex: 'half', keepalive: true });
    report('direct-stream', 'no-throw');
  } catch (e) {
    report('direct-stream', e.name);
  }

  // Source Request with ReadableStream + keepalive: true throws TypeError and leaves source unused.
  var rStream = new Request('/a', { method: 'POST', body: new ReadableStream(), duplex: 'half' });
  try {
    new Request(rStream, { keepalive: true });
    report('src-stream', 'no-throw');
  } catch (e) {
    report('src-stream', e.name);
  }
  report('src-stream-unused', rStream.bodyUsed);

  // Source Request with keepalive: true + replacement ReadableStream throws TypeError.
  var rKeepBody = new Request('/a', { method: 'POST', body: 'hi', keepalive: true });
  try {
    new Request(rKeepBody, { body: new ReadableStream(), duplex: 'half' });
    report('inherit-keep-stream', 'no-throw');
  } catch (e) {
    report('inherit-keep-stream', e.name);
  }
  report('inherit-keep-unused', rKeepBody.bodyUsed);

  // Replacing a streaming body with a non-streaming body or null under keepalive succeeds.
  var rStreamRep1 = new Request('/a', { method: 'POST', body: new ReadableStream(), duplex: 'half' });
  report('replace-str', new Request(rStreamRep1, { body: 'ok', keepalive: true }).keepalive);
  var rStreamRep2 = new Request('/a', { method: 'POST', body: new ReadableStream(), duplex: 'half' });
  report('replace-null', new Request(rStreamRep2, { body: null, keepalive: true }).keepalive);

  // fetch(srcWithStream, { keepalive: true }) rejects with TypeError and does not corrupt the 64 KiB budget.
  var rStreamFetch = new Request('/a', { method: 'POST', body: new ReadableStream(), duplex: 'half' });
  try {
    await fetch(rStreamFetch, { keepalive: true });
    report('fetch-src-stream', 'resolved');
  } catch (e) {
    report('fetch-src-stream', e.name);
  }

  // Exact 64 KiB succeeds; 64 KiB + 1 byte and multibyte UTF-8 over 64 KiB fail with TypeError.
  try {
    var ok64 = await fetch('/a', { method: 'POST', body: 'x'.repeat(65536), keepalive: true });
    // The response comes out at its head; the budget is given back once its body has ended.
    await ok64.arrayBuffer();
    report('exact-65536', ok64.status);
  } catch (e) {
    report('exact-65536', e.name);
  }
  try {
    await fetch('/a', { method: 'POST', body: 'x'.repeat(65537), keepalive: true });
    report('over-65536', 'resolved');
  } catch (e) {
    report('over-65536', e.name);
  }
  try {
    await fetch('/a', { method: 'POST', body: '\\u3042'.repeat(21846), keepalive: true });
    report('over-utf8', 'resolved');
  } catch (e) {
    report('over-utf8', e.name);
  }
  report('beacon-over', navigator.sendBeacon('/a', 'x'.repeat(65537)));

  // Shared 64 KiB budget across concurrent keepalive fetch and sendBeacon.
  var pSlow = fetch('/slow', { method: 'POST', body: 'x'.repeat(40000), keepalive: true });
  var pOver = fetch('/a', { method: 'POST', body: 'x'.repeat(40000), keepalive: true });
  report('shared-beacon-30k', navigator.sendBeacon('/a', 'x'.repeat(30000)));
  report('shared-beacon-20k', navigator.sendBeacon('/a', 'x'.repeat(20000)));
  try {
    await pOver;
    report('shared-second-fetch', 'resolved');
  } catch (e) {
    report('shared-second-fetch', e.name);
  }
  await (await pSlow).arrayBuffer();
  await new Promise(function (r) { setTimeout(r, 150); });
  try {
    var rAfter = await fetch('/a', { method: 'POST', body: 'x'.repeat(60000), keepalive: true });
    report('after-release-60k', rAfter.status);
  } catch (e) {
    report('after-release-60k', e.name);
  }
  report('done', 'yes');
})();
</script>'''

def run_browser(path, extra):
    run = subprocess.run([browser, '--run', '--settle-ms=6000'] + extra + [HOME + path],
                         capture_output=True, text=True, errors='replace', timeout=45)
    got = {}
    for text in (run.stdout + '\n' + run.stderr).splitlines():
        at = text.find('GOT ')
        if at >= 0:
            key, _, value = text[at + 4:].partition(' = ')
            got[key] = value.strip()
    return run.returncode, got, run.stdout + run.stderr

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

# 1. No-store navigation: plain, 307 redirect + SameSite=Strict cookie, cross-origin preflight + POST,
#    same-to-cross redirect + preflight, sendBeacon redirect; non-keepalive fetch & XHR cancelled.
events.clear()
rc, got, out = run_browser('/keep', ['--threads', '--follow=1'])
check('nav-rc', rc == 0 and got.get('next') == 'done', 'rc=%s got=%s' % (rc, got))
check('nav-plain-post', has_event('main', 'POST', '/a', body=b'a', cookie='k=strictval', origin=HOME))
check('nav-redir-hop1', has_event('main', 'POST', '/b', body=b'b', cookie='k=strictval', origin=HOME))
check('nav-redir-hop2', has_event('main', 'POST', '/b2', body=b'b', cookie='k=strictval', origin=HOME))
check('nav-cors-preflight', has_event('other', 'OPTIONS', '/c', origin=HOME))
check('nav-cors-post', has_event('other', 'POST', '/c', body=b'{"c":1}', origin=HOME))
check('nav-same-to-cross-hop1', has_event('main', 'POST', '/to-other', body=b'{"r":1}', origin=HOME))
check('nav-same-to-cross-preflight', has_event('other', 'OPTIONS', '/from-same', origin=HOME))
check('nav-same-to-cross-post', has_event('other', 'POST', '/from-same', body=b'{"r":1}', origin=HOME))
check('nav-beacon-redir', has_event('main', 'POST', '/beacon-b2', body=b'sb', cookie='k=strictval', origin=HOME))
check('nav-nokeep-cancelled', not has_event('main', 'POST', '/nokeep2'))
check('nav-xhr-cancelled', not has_event('main', 'POST', '/xhr-nokeep2'))

# 2. Same-origin iframe removal: keepalive finishes redirect, ordinary fetch cancelled.
events.clear()
rc, got, out = run_browser('/iframe-host', ['--threads'])
check('iframe-rm-rc', rc == 0 and got.get('iframe') == 'done', 'rc=%s got=%s' % (rc, got))
check('iframe-rm-keep', has_event('main', 'POST', '/if-keep2', body=b'ik', cookie='k=strictval', origin=HOME))
check('iframe-rm-nokeep-cancelled', not has_event('main', 'POST', '/if-no2'))

# 3. Same-origin iframe navigation: keepalive finishes redirect, ordinary fetch cancelled.
events.clear()
rc, got, out = run_browser('/ifnav-host', ['--threads'])
check('iframe-nav-rc', rc == 0 and got.get('ifnav') == 'done', 'rc=%s got=%s' % (rc, got))
check('iframe-nav-keep', has_event('main', 'POST', '/ifn-keep2', body=b'nk', origin=HOME))
check('iframe-nav-nokeep-cancelled', not has_event('main', 'POST', '/ifn-no2'))

# 4. Opaque-origin sandboxed iframe: same-origin fails, CORS preflight + POST with Origin: null survives removal.
events.clear()
rc, got, out = run_browser('/opaque-host', ['--threads'])
check('opaque-rc', rc == 0 and got.get('opaque') == 'done', 'rc=%s got=%s' % (rc, got))
check('opaque-same-origin-blocked', got.get('opaque-so') == 'TypeError', 'got=%s' % got.get('opaque-so'))
check('opaque-cors-preflight', has_event('other', 'OPTIONS', '/opaque-c', origin='null'))
check('opaque-cors-post', has_event('other', 'POST', '/opaque-c', body=b'op', origin='null'))

# 5. Back-forward cache held-over overflow: keepalive detaches and finishes redirect, non-keepalive cancelled.
events.clear()
rc, got, out = run_browser('/bf-host', ['--threads', '--follow=1'])
check('bf-rc', rc == 0 and got.get('next') == 'done', 'rc=%s got=%s' % (rc, got))
check('bf-keep', has_event('main', 'POST', '/bf-keep2', body=b'bk', origin=HOME))
check('bf-nokeep-cancelled', not has_event('main', 'POST', '/bf-no2'))

# 6. Streaming response after navigation: detached keepalive drops stream after response head.
events.clear()
rc, got, out = run_browser('/drip-host', ['--threads', '--follow=1'])
check('drip-rc', rc == 0 and got.get('next') == 'done', 'rc=%s got=%s' % (rc, got))
check('drip-closed', has_event('main', 'DRIP_CLOSED', '/drip-post'))

# 7. Explicit AbortSignal.abort() still cancels keepalive fetch.
events.clear()
rc, got, out = run_browser('/abort-host', ['--threads'])
check('abort-rc', rc == 0 and got.get('abort-done') == 'yes', 'rc=%s got=%s' % (rc, got))
check('abort-error', got.get('abort') == 'AbortError', 'got=%s' % got.get('abort'))
check('abort-cancelled', not has_event('main', 'POST', '/abort-keep2'))

# 8. Request / fetch / sendBeacon API, ReadableStream rejection, and shared 64 KiB budget (sync and threads).
API_WANT = {
    'default': 'false',
    'init-true': 'true',
    'copy': 'true',
    'clone': 'true',
    'override-false': 'false',
    'direct-stream': 'TypeError',
    'src-stream': 'TypeError',
    'src-stream-unused': 'false',
    'inherit-keep-stream': 'TypeError',
    'inherit-keep-unused': 'false',
    'replace-str': 'true',
    'replace-null': 'true',
    'fetch-src-stream': 'TypeError',
    'exact-65536': '200',
    'over-65536': 'TypeError',
    'over-utf8': 'TypeError',
    'beacon-over': 'false',
    'shared-second-fetch': 'TypeError',
    'shared-beacon-30k': 'false',
    'shared-beacon-20k': 'true',
    'after-release-60k': '200',
    'done': 'yes',
}
for mode, extra in [('sync', []), ('threads', ['--threads'])]:
    events.clear()
    rc, got, out = run_browser('/api', extra)
    wrong = ['%s=%s want %s' % (k, got.get(k), API_WANT[k]) for k in API_WANT if got.get(k) != API_WANT[k]]
    check('api-' + mode, rc == 0 and not wrong, 'rc=%s %s' % (rc, '; '.join(wrong)))

print('SUMMARY: %d passed, %d failed' % (passed, failed))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
