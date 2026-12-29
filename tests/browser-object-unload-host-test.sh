#!/bin/sh
# Checks on the Linux host that an <object>, <embed> or <iframe> that stops
# showing a document leaves it (its timers stop), that one which keeps it
# goes on, the events each hears, and which elements window.frames counts.
# Last line: browser-object-unload-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-unload-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-object-unload-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import struct
import subprocess
import sys
import threading
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
requests = []


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 2, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress((b"\x00" + b"\xff\x00\x00" * 8) * 8)) + chunk(b"IEND", b""))

# The child ticks a counter of its parent's for as long as it lives.
CHILD = (b"<!DOCTYPE html><title>child</title><body>child<script>"
         b"var k = new URLSearchParams(location.search).get('k');"
         b"setInterval(function () { top.T[k] = (top.T[k] || 0) + 1; }, 40);"
         b"</script>")

# One element for each change; each line says what became of its document.
TABLE = b"""<!DOCTYPE html><div id=box></div><script>
var T = {};
var tag = new URLSearchParams(location.search).get('t');
var at = {object: 'data', embed: 'src', iframe: 'src'}[tag];
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function make(k) {
  var e = document.createElement(tag);
  e.width = 80; e.height = 80;
  if (tag != 'iframe') e.type = 'text/html';
  e.setAttribute(at, '/c.html?k=' + k);
  if (tag == 'object') e.innerHTML = '<b>fb</b>';
  e.events = [];
  e.onload = function () { e.events.push('load'); };
  e.onerror = function () { e.events.push('error'); };
  box.append(e);
  return e;
}
function set(v) { return function (e) { e.setAttribute(at, v); }; }
var ops = {
  noattr: function (e) { e.removeAttribute(at); },
  empty: set(''),
  miss: set('/missing.html'),
  net: set('http://127.0.0.1:1/'),
  redir: set('/redirect'),
  bad: set('http://[zz'),
  scheme: set('zz:q'),
  img: set('/p.png'),
  zip: set('/x.zip'),
  none204: set('/204'),
  csp: set('/deny.html'),
  hidden: function (e) { e.style.display = 'none'; },
  removed: function (e) { e.remove(); }
};
if (tag != 'iframe') ops.type = function (e) { e.type = 'image/png'; };
onload = async function () {
  var list = Object.keys(ops).map(function (k) { return [k, make(k)]; });
  for (var i = 0; i < 100 && !list.every(function (p) { return T[p[0]] > 0; }); i++) await wait(30);
  var docs = {}, windows = {};
  list.forEach(function (p) {
    docs[p[0]] = p[1].contentDocument; windows[p[0]] = p[1].contentWindow;
    p[1].events = [];
    ops[p[0]](p[1]);
  });
  await wait(1200);
  var then = Object.assign({}, T);
  await wait(500);
  list.forEach(function (p) {
    var k = p[0], e = p[1], d = e.contentDocument;
    console.log('R ' + k + ' alive=' + (T[k] > then[k] ? 1 : 0) + ' events=' + e.events.join(',') +
        ' doc=' + (d === null || d === undefined ? 'none' : d === docs[k] ? 'same' : 'new') +
        ' closed=' + (windows[k] ? windows[k].closed : '?') +
        ' fallback=' + (tag == 'object' && e.firstChild.getBoundingClientRect().width > 0 ? 1 : 0));
  });
  console.log('END');
};
</script>"""

COUNT = b"""<!DOCTYPE html><iframe src=/d.html></iframe><object data=/d.html type=text/html></object>
<embed src=/d.html type=text/html><object data=/missing.html type=text/html>fb</object>
<script>onload = function () { setTimeout(function () { console.log('R frames=' + frames.length + ' 1=' + (frames[1] !== undefined)); console.log('END'); }, 400); };</script>"""

# A listener that changes the element while its document is left.
LISTENERS = b"""<!DOCTYPE html><div id=box></div><script>
var T = {};
function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }
function make(k, src) {
  var e = document.createElement('object');
  e.type = 'text/html'; e.data = src; box.append(e); return e;
}
onload = async function () {
  var again = make('again', '/c.html?k=again'), gone = make('gone', '/c.html?k=gone');
  await wait(400);
  again.contentWindow.addEventListener('unload', function () { again.data = '/d.html'; });
  gone.contentWindow.addEventListener('unload', function () { gone.remove(); });
  again.data = '/p.png';
  gone.data = '/p.png';
  var failed = make('failed', '/missing.html');
  failed.onerror = function () { failed.onerror = null; failed.data = '/d.html'; };
  make('once', '/once.html');
  await wait(1000);
  console.log('R again=' + (again.contentDocument && again.contentDocument.title));
  console.log('R gone=' + gone.isConnected);
  console.log('R failed=' + (failed.contentDocument && failed.contentDocument.title));
  console.log('END');
};
</script>"""

UNREACHABLE = b"""<!DOCTYPE html><script>var n = 0;</script><iframe src=http://127.0.0.1:1/ onload=n++></iframe>
<script>onload = function () { setTimeout(function () {
  var f = document.querySelector('iframe'); console.log('R loads=' + n + ' doc=' + (f.contentDocument === null ? 'none' : 'some')); console.log('END'); }, 400); };</script>"""


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def reply(self, status, kind, body, headers=()):
        self.send_response(status)
        if kind:
            self.send_header("Content-Type", kind)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = self.path.split("?")[0]
        requests.append(path)
        html = "text/html; charset=utf-8"
        if path == "/c.html":
            self.reply(200, html, CHILD)
        elif path == "/d.html":
            self.reply(200, html, b"<!DOCTYPE html><title>d</title>d")
        elif path == "/table.html":
            self.reply(200, html, TABLE)
        elif path == "/count.html":
            self.reply(200, html, COUNT)
        elif path == "/listeners.html":
            self.reply(200, html, LISTENERS)
        elif path == "/unreachable.html":
            self.reply(200, html, UNREACHABLE)
        elif path == "/p.png":
            self.reply(200, "image/png", PNG)
        elif path == "/x.zip":
            self.reply(200, "application/zip", b"PK\x05\x06" + bytes(18))
        elif path == "/204":
            self.reply(204, None, b"")
        elif path == "/deny.html":
            self.reply(200, html, b"denied", [("Content-Security-Policy", "frame-ancestors 'none'")])
        elif path == "/redirect":
            self.reply(302, None, b"", [("Location", "http://127.0.0.1:1/")])
        else:
            self.reply(404, html, b"<!DOCTYPE html><title>missing</title>missing")


def check(ok, what):
    global failures
    if not ok:
        print("FAIL: " + what)
        failures += 1


server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = "http://127.0.0.1:%d" % server.server_port


def run(path):
    done = subprocess.run([browser, "--run", "--async", "--threads", "--settle-ms=6000", base + path],
                          cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
    lines = done.stdout.splitlines()
    check(done.returncode == 0 and "END" in lines, "%s: exit %d %s %s" % (path, done.returncode, done.stdout[-600:], done.stderr[-600:]))
    return [line[2:] for line in lines if line.startswith("R ")]


# change: (alive, events, doc) for object, embed and iframe.  An embed has no contentDocument (its doc is always
# none); an address of another origin is one an object or embed does not fetch, so it hears nothing of it.
LEFT = (0, "", "none")
EXPECTED = {
    "noattr": (LEFT, LEFT, (0, "load", "new")),
    "empty": (LEFT, LEFT, (0, "load", "new")),
    "miss": ((0, "error", "none"), (0, "load", "none"), (0, "load", "new")),
    "net": (LEFT, LEFT, (0, "load", "none")),
    "redir": ((0, "error", "none"), (0, "load", "none"), (0, "load", "none")),
    "bad": ((0, "error", "none"), LEFT, (0, "load", "none")),
    "scheme": (LEFT, LEFT, (1, "", "same")),
    "img": ((0, "load", "none"), (0, "load", "none"), (0, "load", "new")),
    "zip": (LEFT, LEFT, (1, "", "same")),
    "none204": (LEFT, LEFT, (1, "", "same")),
    "csp": ((0, "error", "none"), (0, "load", "none"), (0, "load", "none")),
    "hidden": ((1, "", "same"),) * 3,
    "removed": (LEFT,) * 3,
    "type": ((1, "", "same"), (1, "", "same"), None),
}

for index, tag in enumerate(("object", "embed", "iframe")):
    got = {}
    for line in run("/table.html?t=" + tag):
        fields = line.split()
        got[fields[0]] = dict(field.split("=", 1) for field in fields[1:])
    for change, per_tag in EXPECTED.items():
        if per_tag[index] is None:
            continue
        alive, events, doc = per_tag[index]
        if tag == "embed":
            doc = "none"
        row = got.get(change, {})
        check(row.get("alive") == str(alive) and row.get("events") == events and row.get("doc") == doc,
              "%s %s: %s, want alive=%d events=%s doc=%s" % (tag, change, row, alive, events, doc))
        if tag == "object" and alive == 0:
            check(row.get("closed") == "true", "%s %s: window not closed: %s" % (tag, change, row))
        if tag == "object" and alive == 0 and change not in ("img", "removed"):
            check(row.get("fallback") == "1", "%s %s: no fallback: %s" % (tag, change, row))

got = run("/count.html")
check(got == ["frames=3 1=true"], "count: %s" % got)

requests.clear()
got = run("/listeners.html")
check(got == ["again=d", "gone=false", "failed=d"], "listeners: %s" % got)
check(requests.count("/once.html") == 1, "a failed object was loaded %d times" % requests.count("/once.html"))

got = run("/unreachable.html")
check(got == ["loads=1 doc=none"], "unreachable iframe: %s" % got)

server.shutdown()
print("browser-object-unload-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
