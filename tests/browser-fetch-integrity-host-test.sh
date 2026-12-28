#!/bin/sh
# Checks the integrity of fetch() and Request on the Linux host: the member
# and its copies, the metadata (the strongest algorithm alone counts, any of
# its digests is enough, a token that is not known or not well formed counts
# for nothing), a body that comes in parts or is read as a stream, another
# origin's response with and without CORS, a redirect of the manual mode, a
# response without a body, one from the cache, an abort and data: URLs.  A
# response that does not match rejects the promise with a TypeError.
# Last line: browser-fetch-integrity-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fetch-integrity-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fetch-integrity}
name=browser-fetch-integrity-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import base64, hashlib, http.server, json, subprocess, sys, threading, time

browser = sys.argv[1]

def digest(name, body):
    return name + '-' + base64.b64encode(hashlib.new(name, body).digest()).decode()

BAD256 = 'sha256-' + base64.b64encode(bytes(32)).decode()
BAD512 = 'sha512-' + base64.b64encode(bytes(64)).decode()
BODY = b'the body of the response\n' * 40
GOOD = digest('sha256', BODY)

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def do_GET(self):
        path, _, query = self.path.partition('?')
        status, kind, body, extra = 200, 'text/plain', BODY, []
        if path == '/page':
            kind, body = 'text/html; charset=utf-8', PAGE.encode()
        elif path == '/away':
            status, body, extra = 302, b'', [('Location', '/body')]
        elif path == '/empty':
            status, body = 204, b''
        elif path == '/kept':
            extra = [('Cache-Control', 'max-age=600')]
        elif path != '/body':
            status, body = 404, b'none'
        if query == 'cors':
            extra = [('Access-Control-Allow-Origin', '*')]
        self.send_response(status)
        self.send_header('Content-Type', kind)
        if status != 204:
            self.send_header('Content-Length', str(len(body)))
        for key, value in extra:
            self.send_header(key, value)
        self.end_headers()
        if self.command == 'HEAD':
            return
        if query == 'parts':
            for at in range(0, len(body), 300):
                self.wfile.write(body[at:at + 300])
                self.wfile.flush()
                time.sleep(0.05)
            return
        self.wfile.write(body)
    do_HEAD = do_GET

class Server(http.server.ThreadingHTTPServer):
    # A client that closes early is no error of the test.
    def handle_error(self, request, client_address):
        pass

servers = [Server(('127.0.0.1', 0), Handler) for _ in range(2)]
for server in servers:
    threading.Thread(target=server.serve_forever, daemon=True).start()
HOME, OTHER = ['http://127.0.0.1:%d' % s.server_address[1] for s in servers]

size = str(len(BODY))
OK = 'basic 200 ' + size
FAILS = 'TypeError Failed to fetch'
S384, S512 = digest('sha384', BODY), digest('sha512', BODY)
URLSAFE = S512.replace('+', '-').replace('/', '_')
CASES = [
    ['good', '/body', {'integrity': GOOD}, 'basic 200 ' + size],
    ['wrong', '/body', {'integrity': BAD256}, FAILS],
    ['strong-wrong', '/body', {'integrity': GOOD + ' ' + BAD512}, FAILS],
    ['weak-wrong', '/body', {'integrity': BAD256 + ' ' + digest('sha512', BODY)}, 'basic 200 ' + size],
    ['unknown', '/body', {'integrity': 'md5-abcd'}, 'basic 200 ' + size],
    ['empty', '/body', {'integrity': ''}, 'basic 200 ' + size],
    ['parts-good', '/body?parts', {'integrity': GOOD}, 'basic 200 ' + size],
    ['parts-wrong', '/body?parts', {'integrity': BAD256}, FAILS],
    ['cors-good', OTHER + '/body?cors', {'integrity': GOOD}, 'cors 200 ' + size],
    ['cors-wrong', OTHER + '/body?cors', {'integrity': BAD256}, FAILS],
    ['nocors-good', OTHER + '/body', {'mode': 'no-cors', 'integrity': GOOD}, FAILS],
    ['nocors-unknown', OTHER + '/body', {'mode': 'no-cors', 'integrity': 'md5-abcd'}, FAILS],
    ['nocors-empty', OTHER + '/body', {'mode': 'no-cors', 'integrity': ''}, 'opaque 0 0'],
    ['manual', '/away', {'redirect': 'manual', 'integrity': GOOD}, FAILS],
    ['followed', '/away', {'integrity': GOOD}, 'basic 200 ' + size],
    ['head', '/body', {'method': 'HEAD', 'integrity': GOOD}, FAILS],
    ['head-empty', '/body', {'method': 'HEAD', 'integrity': digest('sha256', b'')}, 'basic 200 0'],
    ['no-content', '/empty', {'integrity': digest('sha256', b'')}, 'basic 204 0'],
    ['missing', '/nothing', {'integrity': digest('sha256', b'none')}, 'basic 404 4'],
    ['data-good', 'data:text/plain,abc', {'integrity': digest('sha256', b'abc')}, 'basic 200 3'],
    ['data-wrong', 'data:text/plain,abc', {'integrity': BAD256}, FAILS],
    ['sha384', '/body', {'integrity': S384}, OK],
    ['sha512', '/body', {'integrity': S512}, OK],
    ['unpadded', '/body', {'integrity': S512.rstrip('=')}, OK],
    ['urlsafe', '/body', {'integrity': URLSAFE}, OK],
    ['urlsafe-unpadded', '/body', {'integrity': URLSAFE.rstrip('=')}, OK],
    ['stronger-good', '/body', {'integrity': BAD256 + ' ' + S384}, OK],
    ['stronger-wrong', '/body', {'integrity': BAD512 + ' ' + S384}, FAILS],
    ['either', '/body', {'integrity': BAD512 + ' ' + S512}, OK],
    ['both', '/body', {'integrity': S384 + ' ' + S512}, OK],
    ['neither', '/body', {'integrity': BAD256 + ' ' + BAD512}, FAILS],
    ['cors-empty', OTHER + '/body?cors', {'integrity': ''}, 'cors 200 ' + size],
    ['digest-empty', '/body', {'integrity': 'sha256-'}, OK],
    ['digest-dots', '/body', {'integrity': 'sha256-...'}, OK],
    ['digest-none', '/body', {'integrity': 'sha256'}, OK],
    ['digest-marks', '/body', {'integrity': 'sha256-!?x'}, OK],
    ['upper-wrong', '/body', {'integrity': 'SHA256-' + BAD256[7:]}, OK],
    ['strong-unread-good', '/body', {'integrity': 'sha512-! ' + GOOD}, OK],
    ['strong-unread-wrong', '/body', {'integrity': 'sha512-! ' + BAD256}, FAILS],
    ['dash-wrong', '/body', {'integrity': 'sha-256-' + BAD256[7:]}, FAILS]]
WANT = {c[0]: c[3] for c in CASES}
WANT.update({'member': 'sha256-abc|sha256-abc|sha256-abc||', 'request': 'TypeError', 'stream': OK,
    'abort': 'Error stopped', 'abort-after': 'Error stopped', 'kept-good': 'ok', 'kept-wrong': 'TypeError',
    'replaced-other': 'TypeError', 'replaced-good': 'resolved'})
PAGE = '''<!DOCTYPE html><meta charset="utf-8"><script>
var R = {}, all = %s.map(function (c) {
  return fetch(c[1], c[2]).then(function (r) {
    return r.text().then(function (t) { R[c[0]] = r.type + ' ' + r.status + ' ' + t.length; });
  }, function (e) { R[c[0]] = e.name + ' ' + e.message; });
});
var q = new Request('/body', { integrity: 'sha256-abc' });
R.member = [q.integrity, new Request(q).integrity, q.clone().integrity, new Request(q, { integrity: '' }).integrity, new Request('/body').integrity].join('|');
all.push(fetch(new Request('/body', { integrity: '%s' })).then(function () { R.request = 'ok'; }, function (e) { R.request = e.name; }));
// The body read as a stream.
all.push(fetch('/body?parts', { integrity: '%s' }).then(function (r) {
  var reader = r.body.getReader(), length = 0;
  function more() {
    return reader.read().then(function (part) {
      if (part.done) { R.stream = r.type + ' ' + r.status + ' ' + length; return; }
      length += part.value.length;
      return more();
    });
  }
  return more();
}, function (e) { R.stream = e.name; }));
// An abort before the response, and one after it is out, before its body is read.
var early = new AbortController();
all.push(fetch('/body?parts', { integrity: '%s', signal: early.signal }).then(function () { R.abort = 'resolved'; }, function (e) { R.abort = e.name + ' ' + e.message; }));
early.abort(new Error('stopped'));
var late = new AbortController();
all.push(fetch('/body', { integrity: '%s', signal: late.signal }).then(function (r) {
  late.abort(new Error('stopped'));
  return r.body.getReader().read().then(function () { R['abort-after'] = 'read'; }, function (e) { R['abort-after'] = e.name + ' ' + e.message; });
}, function (e) { R['abort-after'] = 'rejected ' + e.name; }));
// A response the cache holds is judged as one from the network is.
all.push(fetch('/kept').then(function (r) { return r.text(); }).then(function () {
  return Promise.all([
    fetch('/kept', { cache: 'force-cache', integrity: '%s' }).then(function () { R['kept-good'] = 'ok'; }, function (e) { R['kept-good'] = e.name; }),
    fetch('/kept', { cache: 'force-cache', integrity: '%s' }).then(function () { R['kept-wrong'] = 'ok'; }, function (e) { R['kept-wrong'] = e.name; })]);
}));
// A page that replaces Uint8Array does not change which bytes are judged.
function replaced(name, integrity) {
  var real = window.Uint8Array;
  window.Uint8Array = function () { return new real([101, 118, 105, 108]); };
  var asked = fetch('/body', { integrity: integrity });
  return asked.then(function () { R[name] = 'resolved'; }, function (e) { R[name] = e.name; }).then(function () { window.Uint8Array = real; });
}
Promise.all(all).then(function () { return replaced('replaced-other', '%s'); }).then(function () { return replaced('replaced-good', '%s'); })
  .then(function () { console.log('RES ' + JSON.stringify(R)); });
</script>''' % (json.dumps([c[:3] for c in CASES]), BAD256, GOOD, GOOD, GOOD, GOOD, BAD256, digest('sha256', b'evil'), GOOD)

failed = 0
for mode, extra in [('sync', []), ('async', ['--async']), ('threads', ['--threads'])]:
    run = subprocess.run([browser, '--run', '--settle-ms=8000'] + extra + [HOME + '/page'], capture_output=True, text=True, errors='replace', timeout=60)
    got = None
    for line in (run.stdout + '\n' + run.stderr).splitlines():
        at = line.find('RES {')
        if at >= 0:
            got = json.JSONDecoder().raw_decode(line[at + 4:])[0]
    if got is None:
        print('FAIL %s: no result (exit %d)' % (mode, run.returncode))
        failed += 1
        continue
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
