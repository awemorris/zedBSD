#!/bin/sh
# Checks a fetch() response whose body has all come when its signal is
# aborted: every method that reads the body rejects with the signal's reason
# and leaves the body unused, on the response and on its clones made before or
# after the abort.  A body already read stays read, and the bodies of a
# Request and of a script's own Response do not hear of a signal.
# Last line: browser-fetch-abort-body-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fetch-abort-body-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fetch-abort-body}
name=browser-fetch-abort-body-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

browser = sys.argv[1]

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def do_GET(self):
        kind, body = 'application/json', b'{"a":1}'
        if self.path == '/page':
            kind, body = 'text/html; charset=utf-8', PAGE.encode()
        elif self.path == '/empty':
            body = b''
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

class Server(http.server.ThreadingHTTPServer):
    # A client that closes early is no error of the test.
    def handle_error(self, request, client_address):
        pass

server = Server(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
HOME = 'http://127.0.0.1:%d' % server.server_address[1]

PAGE = '''<!DOCTYPE html><meta charset="utf-8"><script>
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
async function said(p) {
  try { var v = await p; return 'ok ' + (typeof v === 'string' ? v : typeof v); }
  catch (e) { return e && e.name ? e.name : 'value ' + e; }
}
// A response whose whole body has come; first runs before its abort and then after it.
async function aborted(url, reason, first, then) {
  var c = new AbortController(), r = await fetch(url, { signal: c.signal });
  await wait(150);
  if (first) await first(r);
  if (reason === undefined) c.abort(); else c.abort(reason);
  return await then(r);
}
async function line(name, value) { console.log('GOT ' + name + ' = ' + await value); }
(async function () {
  var methods = ['text', 'json', 'arrayBuffer', 'blob', 'formData', 'bytes'], i, kept, c, r;
  for (i = 0; i < methods.length; i++) {
    await line(methods[i], aborted('/body', undefined, null, async function (r) {
      return await said(r[methods[i]]()) + ' ' + r.bodyUsed + ' ' + await said(r[methods[i]]());
    }));
  }
  await line('reason', aborted('/body', 'why', null, function (r) { return said(r.text()); }));
  await line('stream', aborted('/body', 'why', null, function (r) { return said(r.body.getReader().read()); }));
  await line('stream-held', aborted('/body', undefined, function (r) { r.body; }, function (r) { return said(r.text()); }));
  await line('empty', aborted('/empty', undefined, null, function (r) { return said(r.text()); }));
  await line('data', aborted('data:text/plain,hey', undefined, null, function (r) { return said(r.text()); }));
  await line('clone-before', aborted('/body', undefined, function (r) { kept = r.clone(); }, async function (r) {
    return await said(r.text()) + ' ' + await said(kept.text());
  }));
  await line('clone-stream', aborted('/body', undefined, function (r) { kept = r.clone(); }, function (r) {
    return said(kept.body.getReader().read());
  }));
  await line('clone-after', aborted('/body', undefined, null, async function (r) {
    kept = r.clone();
    return await said(kept.text()) + ' ' + await said(r.text());
  }));
  await line('read-before', aborted('/body', undefined, async function (r) { kept = await r.text(); }, async function (r) {
    return kept + ' ' + await said(r.text());
  }));
  c = new AbortController();
  r = new Request('/body', { method: 'POST', body: 'abc', signal: c.signal });
  c.abort();
  await line('request', said(r.text()));
  await line('own', said(new Response('abc').text()));
  await line('not-aborted', said((await fetch('/body', { signal: new AbortController().signal })).text()));
  console.log('GOT done = yes');
})();
</script>'''

ABORT = 'AbortError false AbortError'
WANT = {'text': ABORT, 'json': ABORT, 'arrayBuffer': ABORT, 'blob': ABORT, 'formData': ABORT, 'bytes': ABORT,
    'reason': 'value why', 'stream': 'value why', 'stream-held': 'AbortError', 'empty': 'AbortError', 'data': 'AbortError',
    'clone-before': 'AbortError AbortError', 'clone-stream': 'AbortError', 'clone-after': 'AbortError AbortError',
    'read-before': '{"a":1} TypeError', 'request': 'ok abc', 'own': 'ok abc', 'not-aborted': 'ok {"a":1}', 'done': 'yes'}

failed = 0
for mode, extra in [('sync', []), ('threads', ['--threads'])]:
    run = subprocess.run([browser, '--run', '--settle-ms=6000'] + extra + [HOME + '/page'], capture_output=True, text=True, errors='replace', timeout=60)
    got = {}
    for text in (run.stdout + '\n' + run.stderr).splitlines():
        at = text.find('GOT ')
        if at >= 0:
            key, _, value = text[at + 4:].partition(' = ')
            got[key] = value.strip()
    wrong = ['%s=%s want %s' % (n, got.get(n), WANT[n]) for n in WANT if got.get(n) != WANT[n]]
    failed += len(wrong)
    print('%s %s: %d of %d%s' % ('FAIL' if wrong else 'PASS', mode, len(WANT) - len(wrong), len(WANT), ''.join('\n    ' + w for w in wrong)))
sys.exit(1 if failed else 0)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
