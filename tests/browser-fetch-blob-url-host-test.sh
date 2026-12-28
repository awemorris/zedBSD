#!/bin/sh
# Checks on the Linux host that fetch() and XMLHttpRequest read an object URL (blob:): the status, the type, the URL without
# its fragment and the Content-Type and Content-Length of the response; only a GET; a URL revoked right after the request
# still answers and one revoked before does not; each responseType and a synchronous request; a document of the same origin
# reads it and one of another origin or of an opaque one does not; and connect-src has to name blob:.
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
    try { x.send(); } catch (e) { say(name, e.name); done(); }
    if (o.after) o.after(x);
  });
}
"""

MAIN = r"""
(async function () {
  var u = make('hello world', 'text/plain'), v, n = 0, a, r, x;
  await get('plain', u);
  await get('type', make('x', 'Text/HTML; Charset=UTF-8'));
  await get('no type', make('x'));
  await get('empty', make('', 'text/plain'));
  await get('fragment', u + '#abc');
  await get('query', u + '?a');
  await get('Request', new Request(u));
  await get('no-cors', u, { mode: 'no-cors' });
  await get('HEAD', u, { method: 'HEAD' });
  await get('POST', u, { method: 'POST', body: 'a' });
  await get('integrity', u, { integrity: 'sha256-uU0nuZNNPgilLlLX2n2r+sSE7+N6U4DukIj3rOLvzek=' });
  await get('bad integrity', u, { integrity: 'sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=' });
  a = new AbortController();
  r = get('aborted', u, { signal: a.signal });
  a.abort();
  await r;
  v = make('gone', 'text/plain');
  r = get('revoked after', v);
  URL.revokeObjectURL(v);
  await r;
  await get('revoked before', v);
  if (window.MediaSource) await get('media source', URL.createObjectURL(new MediaSource()));
  else say('media source', 'TypeError');
  r = await (await fetch(make('x', 'image/png'))).blob();
  say('to a Blob', r.size + ' ' + r.type);
  r = new Uint8Array(8388608); r[0] = 1; r[8388607] = 2;
  r = new Uint8Array(await (await fetch(URL.createObjectURL(new Blob([r])))).arrayBuffer());
  say('large', r.length + ' ' + r[0] + ' ' + r[8388607]);
  await xhr('xhr', u);
  await xhr('xhr empty', make('', 'text/plain'));
  await xhr('xhr fragment', u + '#abc');
  await xhr('xhr POST', u, { method: 'POST' });
  await xhr('xhr arraybuffer', u, { type: 'arraybuffer' });
  await xhr('xhr blob', u, { type: 'blob' });
  await xhr('xhr json', make('{"a":1}', 'application/json'), { type: 'json' });
  await xhr('xhr document', make('<p>a</p>', 'text/html'), { type: 'document' });
  v = make('gone', 'text/plain');
  await xhr('xhr revoked after', v, { after: function () { URL.revokeObjectURL(v); } });
  await xhr('xhr revoked before', v);
  await xhr('sync', u, { sync: true });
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
  await xhr('same frame, its URL here, sync', r, { sync: true });
  await frame('/child?sibling&' + r);
  await get('sandbox, its URL here', await frame('/child?sandbox&' + u, true));
  await get('other origin, its URL here', await frame('@OTHER@/child?other&' + u));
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
  await xhr(a[0] + ' frame xhr', a[1]);
  await xhr(a[0] + ' frame sync', a[1], { sync: true });
  await get(a[0] + ' frame own', own);
  parent.postMessage(own, '*');
})();
"""

HELLO = "200 OK basic false true content-length=11,content-type=text/plain hello world"
XHELLO = "200 OK true content-length: 11,content-type: text/plain, "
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
    "aborted": "AbortError",
    "revoked after": "200 OK basic false true content-length=4,content-type=text/plain gone",
    "revoked before": "TypeError",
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
    "xhr revoked after": "200 OK true content-length: 4,content-type: text/plain, gone 1 2 3 progress4/4 4 load loadend",
    "xhr revoked before": ERROR,
    "sync": XHELLO + "hello world 1 4 load loadend",
    "sync revoked": "NetworkError",
    "sync POST": "NetworkError",
    "reused": "1 second",
    "end": "",
}
FRAMES = {
    "same frame, its URL here": OWN,
    "same frame, its URL here, sync": "200 OK true content-length: 3,content-type: text/plain, own 1 4 load loadend",
    "sandbox, its URL here": "TypeError",
    "other origin, its URL here": "TypeError",
}
for name in ("same", "sibling", "blob", "sandbox", "other", "self", "star"):
    reads = name in ("same", "sibling", "blob")
    text = "own" if name == "sibling" else "hello world"
    head = "content-length: %d,content-type: text/plain, " % len(text)
    FRAMES[name + " frame"] = "TypeError" if not reads else OWN if name == "sibling" else HELLO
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
