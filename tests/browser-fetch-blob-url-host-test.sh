#!/bin/sh
# Checks on the Linux host that fetch() and XMLHttpRequest read an object URL (blob:): the status, the type, the URL without
# its fragment and the Content-Type and Content-Length of the response; only a GET; single byte Range headers (206 Partial
# Content, Content-Range, whitespace and malformed/out-of-range/empty rejections); a URL revoked after new Request() or
# xhr.open() still answers (including clone(), new Request(req) and repeated fetches) while one revoked before does not;
# each responseType and a synchronous request; a document of the same origin reads it and one of another origin or of an
# opaque one does not (even through new Request()); and connect-src has to name blob:.
# Last line: browser-fetch-blob-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fetch-blob-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
ROOT=$(pwd)
BROWSER=${BROWSER:-$ROOT/build/browser-linux/bin/browser}
PYTHON=${PYTHON:-/usr/bin/python3}
WORK=${1:-$ROOT/build/tmp/browser-fetch-blob-url}
[ -x "$BROWSER" ] || { echo "browser-fetch-blob-url-host-test: FAIL (build)"; exit 1; }
mkdir -p "$WORK" || exit 1

"$PYTHON" -I - "$WORK" "$BROWSER" <<'PY'
import http.server
import os
import subprocess
import sys
import threading
import urllib.parse

work, browser = sys.argv[1], sys.argv[2]

LIB = r"""
function say(name, value) { console.log('CASE ' + name + ' | ' + value); }
function make(text, type) { return URL.createObjectURL(new Blob([text], type === undefined ? {} : { type: type })); }
async function get(name, url, init) {
  var r, h = [];
  try { r = await fetch(url, init); } catch (e) { say(name, e.name); return; }
  r.headers.forEach(function (v, k) { h.push(k + '=' + v); });
  say(name, [r.status, r.statusText, r.type, r.redirected, r.url === String(url.url || url).split('#')[0], h.join(','), await r.text()].join(' '));
}
function xhr(name, url, o) {
  o = o || {};
  return new Promise(function (done) {
    var x = new XMLHttpRequest(), ev = [];
    ['readystatechange', 'progress', 'load', 'error', 'loadend'].forEach(function (t) {
      x.addEventListener(t, function (e) {
        var v;
        ev.push(t === 'readystatechange' ? x.readyState : t + (t === 'progress' ? e.loaded + '/' + e.total : ''));
        if (t !== 'loadend') return;
        v = x.response;
        if (v instanceof ArrayBuffer) v = 'buffer ' + v.byteLength;
        else if (v instanceof Blob) v = 'blob ' + v.size + ' ' + v.type;
        else if (v instanceof Document) v = 'document ' + v.querySelector('p').textContent;
        else if (o.type === 'json') v = JSON.stringify(v);
        say(name, [x.status, x.statusText, x.responseURL === url.split('#')[0], x.getAllResponseHeaders().replace(/\r\n/g, ','), v, ev.join(' ')].join(' '));
        done();
      });
    });
    x.open(o.method || 'GET', url, !o.sync);
    if (o.type) x.responseType = o.type;
    if (o.headers) Object.keys(o.headers).forEach(function (k) { x.setRequestHeader(k, o.headers[k]); });
    if (o.afterOpen) o.afterOpen(x);
    try { x.send(); } catch (e) { say(name, e.name); done(); }
    if (o.after) o.after(x);
  });
}
"""

MAIN = r"""
(async function () {
  var u = make('hello world', 'text/plain'), eblob = make('', 'text/plain'), v, n = 0, a, r, x, ranges, i, sb, ot;
  await get('plain', u);
  await get('type', make('x', 'Text/HTML; Charset=UTF-8'));
  await get('no type', make('x'));
  await get('empty', eblob);
  await get('fragment', u + '#abc');
  await get('query', u + '?a');
  await get('Request', new Request(u));
  await get('no-cors', u, { mode: 'no-cors' });
  await get('HEAD', u, { method: 'HEAD' });
  await get('POST', u, { method: 'POST', body: 'a' });
  await get('integrity', u, { integrity: 'sha256-uU0nuZNNPgilLlLX2n2r+sSE7+N6U4DukIj3rOLvzek=' });
  await get('bad integrity', u, { integrity: 'sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=' });
  ranges = [
    ['range 0-4', 'bytes=0-4'],
    ['range 6-', 'bytes=6-'],
    ['range -5', 'bytes=-5'],
    ['range 0-100', 'bytes=0-100'],
    ['range -100', 'bytes=-100'],
    ['range 0-0', 'bytes=0-0'],
    ['range 10-10', 'bytes=10-10'],
    ['range overflow end', 'bytes=0-99999999999999999999'],
    ['range ws after eq', 'bytes= 0-4'],
    ['range ws before dash', 'bytes=0 -4'],
    ['range ws after dash', 'bytes=0- 4'],
    ['range tab after eq', 'bytes=\t0-4'],
    ['range ws before eq', 'bytes =0-4'],
    ['range ws trailing', 'bytes=0-4 '],
    ['range out 11-', 'bytes=11-'],
    ['range reversed', 'bytes=5-2'],
    ['range -0', 'bytes=-0'],
    ['range multi', 'bytes=0-1,3-4'],
    ['range empty spec', 'bytes='],
    ['range dash only', 'bytes=-'],
    ['range bad unit', 'items=0-1'],
    ['range no eq', 'bytes 0-1'],
    ['range upper unit', 'BYTES=0-4'],
    ['range alpha', 'bytes=a-4'],
    ['range overflow start', 'bytes=99999999999999999999-'],
    ['range plus start', 'bytes=+0-4'],
    ['range plus end', 'bytes=0-+4'],
    ['range double dash', 'bytes=--5'],
    ['range empty value', '']
  ];
  for (i = 0; i < ranges.length; i++) await get(ranges[i][0], u, { headers: { Range: ranges[i][1] } });
  await get('range empty blob 0-', eblob, { headers: { Range: 'bytes=0-' } });
  await get('range empty blob -5', eblob, { headers: { Range: 'bytes=-5' } });
  await get('range no type', make('notype'), { headers: { Range: 'bytes=0-1' } });
  await get('range HEAD', u, { method: 'HEAD', headers: { Range: 'bytes=0-1' } });
  await get('range no-cors', u, { mode: 'no-cors', headers: { Range: 'bytes=0-1' } });
  await get('range integrity', u, { headers: { Range: 'bytes=0-4' }, integrity: 'sha256-LPJNul+wow4m6DsqxbninhsWHlwfp0JecwQzYpOLmCQ=' });
  a = new AbortController();
  r = get('aborted', u, { signal: a.signal });
  a.abort();
  await r;
  v = make('gone', 'text/plain');
  r = get('revoked after', v);
  URL.revokeObjectURL(v);
  await r;
  await get('revoked before', v);
  v = make('rv', 'text/plain');
  r = new Request(v);
  URL.revokeObjectURL(v);
  await get('revoked after Request clone', r.clone());
  await get('revoked after Request copy', new Request(r));
  await get('revoked after Request first', r);
  await get('revoked after Request second', r);
  await get('revoked after Request range', r, { headers: { Range: 'bytes=1-1' } });
  await get('revoked Request url string', r.url);
  if (window.MediaSource) await get('media source', URL.createObjectURL(new MediaSource()));
  else say('media source', 'TypeError');
  r = await (await fetch(make('x', 'image/png'))).blob();
  say('to a Blob', r.size + ' ' + r.type);
  r = new Uint8Array(8388608); r[0] = 1; r[8388607] = 2;
  r = new Uint8Array(await (await fetch(URL.createObjectURL(new Blob([r])))).arrayBuffer());
  say('large', r.length + ' ' + r[0] + ' ' + r[8388607]);
  await xhr('xhr', u);
  await xhr('xhr empty', eblob);
  await xhr('xhr fragment', u + '#abc');
  await xhr('xhr POST', u, { method: 'POST' });
  await xhr('xhr arraybuffer', u, { type: 'arraybuffer' });
  await xhr('xhr blob', u, { type: 'blob' });
  await xhr('xhr json', make('{"a":1}', 'application/json'), { type: 'json' });
  await xhr('xhr document', make('<p>a</p>', 'text/html'), { type: 'document' });
  await xhr('xhr range 0-4', u, { headers: { Range: 'bytes=0-4' } });
  await xhr('xhr range -5', u, { headers: { Range: 'bytes=-5' } });
  await xhr('xhr range out', u, { headers: { Range: 'bytes=50-' } });
  await xhr('xhr range upper unit', u, { headers: { Range: 'BYTES=0-4' } });
  await xhr('xhr range empty blob', eblob, { headers: { Range: 'bytes=-5' } });
  v = make('gone', 'text/plain');
  await xhr('xhr revoked after', v, { after: function () { URL.revokeObjectURL(v); } });
  await xhr('xhr revoked before', v);
  v = make('rv', 'text/plain');
  await xhr('xhr revoked after open', v, { afterOpen: function () { URL.revokeObjectURL(v); } });
  v = make('rv', 'text/plain');
  await xhr('xhr revoked after open range', v, { headers: { Range: 'bytes=0-0' }, afterOpen: function () { URL.revokeObjectURL(v); } });
  await xhr('sync', u, { sync: true });
  await xhr('sync range 0-4', u, { sync: true, headers: { Range: 'bytes=0-4' } });
  await xhr('sync range -5', u, { sync: true, headers: { Range: 'bytes=-5' } });
  await xhr('sync range out', u, { sync: true, headers: { Range: 'bytes=50-' } });
  await xhr('sync range empty blob', eblob, { sync: true, headers: { Range: 'bytes=0-' } });
  v = make('rv', 'text/plain');
  await xhr('sync revoked after open', v, { sync: true, afterOpen: function () { URL.revokeObjectURL(v); } });
  await xhr('sync revoked', v, { sync: true });
  await xhr('sync POST', u, { sync: true, method: 'POST' });
  // The end of a request a script gave up does not come to the next one of the same object.
  x = new XMLHttpRequest();
  x.open('GET', u); x.send(); x.abort();
  x.onload = function () { n++; say('reused', n + ' ' + x.responseText); };
  x.open('GET', make('second')); x.send();
  await new Promise(function (d) { setTimeout(d, 50); });
  if (location.protocol === 'file:') { say('end', ''); return; }
  function frame(src, sandbox) {
    return new Promise(function (d) {
      var i = document.createElement('iframe');
      addEventListener('message', function on(e) { if (e.source === i.contentWindow) { removeEventListener('message', on); d(e.data); } });
      if (sandbox) i.setAttribute('sandbox', 'allow-scripts');
      i.src = src;
      document.body.appendChild(i);
    });
  }
  r = await frame('/child?same&' + u);
  await get('same frame, its URL here', r);
  await get('same frame, its Request here', new Request(r));
  await xhr('same frame, its URL here, sync', r, { sync: true });
  await frame('/child?sibling&' + r);
  sb = await frame('/child?sandbox&' + u, true);
  await get('sandbox, its URL here', sb);
  await get('sandbox, its Request here', new Request(sb));
  ot = await frame('@OTHER@/child?other&' + u);
  await get('other origin, its URL here', ot);
  await get('other origin, its Request here', new Request(ot));
  await frame("/child?self&" + u + "&connect-src 'self'");
  await frame('/child?star&' + u + '&connect-src *');
  await frame('/child?blob&' + u + '&connect-src blob:');
  say('end', '');
})();
"""

CHILD = r"""
(async function () {
  var a = decodeURIComponent(location.search.slice(1)).split('&'), own = make('own', 'text/plain');
  await get(a[0] + ' frame', a[1]);
  await get(a[0] + ' frame Request', new Request(a[1]));
  await xhr(a[0] + ' frame xhr', a[1]);
  await xhr(a[0] + ' frame sync', a[1], { sync: true });
  await get(a[0] + ' frame own', own);
  parent.postMessage(own, '*');
})();
"""

HELLO = "200 OK basic false true content-length=11,content-type=text/plain hello world"
XHELLO = "200 OK true content-length: 11,content-type: text/plain, "
RV = "200 OK basic false true content-length=2,content-type=text/plain rv"
P_HELLO = "206 Partial Content basic false true content-length=5,content-range=bytes 0-4/11,content-type=text/plain hello"
P_WORLD = "206 Partial Content basic false true content-length=5,content-range=bytes 6-10/11,content-type=text/plain world"
P_ALL = "206 Partial Content basic false true content-length=11,content-range=bytes 0-10/11,content-type=text/plain hello world"
OWN = "200 OK basic false true content-length=3,content-type=text/plain own"
ERROR = "0  false   1 4 error loadend"
WANT = {
    "plain": HELLO,
    "type": "200 OK basic false true content-length=1,content-type=text/html; charset=utf-8 x",
    "no type": "200 OK basic false true content-length=1,content-type= x",
    "empty": "200 OK basic false true content-length=0,content-type=text/plain",
    "fragment": HELLO,
    "query": "TypeError",
    "Request": HELLO,
    "no-cors": HELLO,
    "HEAD": "TypeError",
    "POST": "TypeError",
    "integrity": HELLO,
    "bad integrity": "TypeError",
    "range 0-4": P_HELLO,
    "range 6-": P_WORLD,
    "range -5": P_WORLD,
    "range 0-100": P_ALL,
    "range -100": P_ALL,
    "range 0-0": "206 Partial Content basic false true content-length=1,content-range=bytes 0-0/11,content-type=text/plain h",
    "range 10-10": "206 Partial Content basic false true content-length=1,content-range=bytes 10-10/11,content-type=text/plain d",
    "range overflow end": P_ALL,
    "range ws after eq": P_HELLO,
    "range ws before dash": P_HELLO,
    "range ws after dash": P_HELLO,
    "range tab after eq": P_HELLO,
    "range ws before eq": P_HELLO,
    "range ws trailing": P_HELLO,
    "range out 11-": "TypeError",
    "range reversed": "TypeError",
    "range -0": "TypeError",
    "range multi": "TypeError",
    "range empty spec": "TypeError",
    "range dash only": "TypeError",
    "range bad unit": "TypeError",
    "range no eq": "TypeError",
    "range upper unit": "TypeError",
    "range alpha": "TypeError",
    "range overflow start": "TypeError",
    "range plus start": "TypeError",
    "range plus end": "TypeError",
    "range double dash": "TypeError",
    "range empty value": "TypeError",
    "range empty blob 0-": "TypeError",
    "range empty blob -5": "TypeError",
    "range no type": "206 Partial Content basic false true content-length=2,content-range=bytes 0-1/6,content-type= no",
    "range HEAD": "TypeError",
    "range no-cors": HELLO,
    "range integrity": P_HELLO,
    "aborted": "AbortError",
    "revoked after": "200 OK basic false true content-length=4,content-type=text/plain gone",
    "revoked before": "TypeError",
    "revoked after Request clone": RV,
    "revoked after Request copy": RV,
    "revoked after Request first": RV,
    "revoked after Request second": RV,
    "revoked after Request range": "206 Partial Content basic false true content-length=1,content-range=bytes 1-1/2,content-type=text/plain v",
    "revoked Request url string": "TypeError",
    "media source": "TypeError",
    "to a Blob": "1 image/png",
    "large": "8388608 1 2",
    "xhr": XHELLO + "hello world 1 2 3 progress11/11 4 load loadend",
    "xhr empty": "200 OK true content-length: 0,content-type: text/plain,  1 2 4 load loadend",
    "xhr fragment": XHELLO + "hello world 1 2 3 progress11/11 4 load loadend",
    "xhr POST": ERROR,
    "xhr arraybuffer": XHELLO + "buffer 11 1 2 3 progress11/11 4 load loadend",
    "xhr blob": XHELLO + "blob 11 text/plain 1 2 3 progress11/11 4 load loadend",
    "xhr json": '200 OK true content-length: 7,content-type: application/json, {"a":1} 1 2 3 progress7/7 4 load loadend',
    "xhr document": "200 OK true content-length: 8,content-type: text/html, document a 1 2 3 progress8/8 4 load loadend",
    "xhr range 0-4": "206 Partial Content true content-length: 5,content-range: bytes 0-4/11,content-type: text/plain, hello 1 2 3 progress5/5 4 load loadend",
    "xhr range -5": "206 Partial Content true content-length: 5,content-range: bytes 6-10/11,content-type: text/plain, world 1 2 3 progress5/5 4 load loadend",
    "xhr range out": ERROR,
    "xhr range upper unit": ERROR,
    "xhr range empty blob": ERROR,
    "xhr revoked after": "200 OK true content-length: 4,content-type: text/plain, gone 1 2 3 progress4/4 4 load loadend",
    "xhr revoked before": ERROR,
    "xhr revoked after open": "200 OK true content-length: 2,content-type: text/plain, rv 1 2 3 progress2/2 4 load loadend",
    "xhr revoked after open range": "206 Partial Content true content-length: 1,content-range: bytes 0-0/2,content-type: text/plain, r 1 2 3 progress1/1 4 load loadend",
    "sync": XHELLO + "hello world 1 4 load loadend",
    "sync range 0-4": "206 Partial Content true content-length: 5,content-range: bytes 0-4/11,content-type: text/plain, hello 1 4 load loadend",
    "sync range -5": "206 Partial Content true content-length: 5,content-range: bytes 6-10/11,content-type: text/plain, world 1 4 load loadend",
    "sync range out": "NetworkError",
    "sync range empty blob": "NetworkError",
    "sync revoked after open": "200 OK true content-length: 2,content-type: text/plain, rv 1 4 load loadend",
    "sync revoked": "NetworkError",
    "sync POST": "NetworkError",
    "reused": "1 second",
    "end": "",
}
FRAMES = {
    "same frame, its URL here": OWN,
    "same frame, its Request here": OWN,
    "same frame, its URL here, sync": "200 OK true content-length: 3,content-type: text/plain, own 1 4 load loadend",
    "sandbox, its URL here": "TypeError",
    "sandbox, its Request here": "TypeError",
    "other origin, its URL here": "TypeError",
    "other origin, its Request here": "TypeError",
}
for name in ("same", "sibling", "blob", "sandbox", "other", "self", "star"):
    reads = name in ("same", "sibling", "blob")
    text = "own" if name == "sibling" else "hello world"
    head = "content-length: %d,content-type: text/plain, " % len(text)
    FRAMES[name + " frame"] = "TypeError" if not reads else OWN if name == "sibling" else HELLO
    FRAMES[name + " frame Request"] = "TypeError" if not reads else OWN if name == "sibling" else HELLO
    FRAMES[name + " frame xhr"] = "200 OK true " + head + "%s 1 2 3 progress%d/%d 4 load loadend" % (text, len(text), len(text)) if reads else ERROR
    FRAMES[name + " frame sync"] = "200 OK true " + head + text + " 1 4 load loadend" if reads else "NetworkError"
    FRAMES[name + " frame own"] = "TypeError" if name in ("self", "star") else OWN

ports = []


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        path, _, query = self.path.partition("?")
        script = CHILD if path == "/child" else MAIN.replace("@OTHER@", "http://127.0.0.1:%d" % ports[1])
        body = ("<!DOCTYPE html><body><script>" + LIB + script + "</script>").encode()
        parts = urllib.parse.unquote(query).split("&")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        if len(parts) > 2:
            self.send_header("Content-Security-Policy", parts[2])
        self.end_headers()
        self.wfile.write(body)


def run(name, where, options, want):
    got = {}
    try:
        out = subprocess.run([browser, "--run", "--settle-ms=20000"] + options + [where], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90).stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired as late:
        out = (late.stdout or b"").decode("utf-8", "replace")
    with open(os.path.join(work, name + ".txt"), "w") as file:
        file.write(out)
    for line in out.splitlines():
        if line.startswith("CASE "):
            key, _, value = line[5:].partition(" | ")
            got.setdefault(key, []).append(value.strip())
    bad = 0
    for key, value in want.items():
        if got.get(key) != [value.strip()]:
            bad += 1
            print("FAIL: %s: %s: %r, not %r" % (name, key, got.get(key), value.strip()))
    print("%s: %d of %d" % (name, len(want) - bad, len(want)))
    return bad


servers = [http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) for _ in range(2)]
for server in servers:
    ports.append(server.server_port)
    threading.Thread(target=server.serve_forever, daemon=True).start()
page = os.path.join(work, "page.html")
with open(page, "w") as file:
    file.write("<!DOCTYPE html><body><script>" + LIB + MAIN + "</script>")
failures = run("file", page, [], WANT)
failures += run("http", "http://127.0.0.1:%d/" % ports[0], ["--threads"], dict(WANT, **FRAMES))
failures += run("http-async", "http://127.0.0.1:%d/" % ports[0], ["--async"], dict(WANT, **FRAMES))
for server in servers:
    server.shutdown()
sys.exit(1 if failures else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-fetch-blob-url-host-test: PASS"
else
	echo "browser-fetch-blob-url-host-test: FAIL"
fi
exit $status
