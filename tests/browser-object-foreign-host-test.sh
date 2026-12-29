#!/bin/sh
# Checks on the Linux host that an <object> or <embed> shows a picture, an SVG
# or an HTML document of another origin and of a data: URL, which events it
# hears, what Cross-Origin-Resource-Policy refuses of a picture, what the page
# and the document inside can read of each other, and the Sec-Fetch-Dest of each
# request.  The expected values are Chromium's.
# Last line: browser-object-foreign-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-foreign-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-object-foreign-host-test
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
import base64
import struct
import subprocess
import sys
import threading
import urllib.parse
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
# (server port, path with query, Sec-Fetch-Dest) of every request.
requests = []


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 20, 20, 8, 2, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress((b"\x00" + b"\xff\x00\x00" * 20) * 20)) + chunk(b"IEND", b""))
SVG = (b'<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20">'
       b'<rect width="100%" height="100%" fill="#008000"/></svg>')
# The document inside tells its parent whether it could read the parent, and posts a message the parent hears.
CHILD = (b"<!DOCTYPE html><title>child</title><body>child<script>"
         b"var read = 'readable';"
         b"try { parent.document.title; } catch (x) { read = x.name; }"
         b"parent.postMessage('child ' + read + ' ' + new URLSearchParams(location.search).get('k'), '*');"
         b"</script>")

# The rows of the other origin's answers: one object and one embed for each.
TABLE = b"""<!DOCTYPE html><meta charset=utf-8><body><div id=box></div><script>
var other = 'http://' + location.hostname + ':OTHERPORT';
var rows = ROWS;
var made = [];
['object', 'embed'].forEach(function (tag) {
  rows.forEach(function (row) {
    var e = document.createElement(tag), events = [];
    e.width = 80; e.height = 60;
    e.onload = function () { events.push('load'); };
    e.onerror = function () { events.push('error'); };
    var url = row[1].replace('OTHER', other).replace('WHO', tag);
    e.setAttribute(tag === 'object' ? 'data' : 'src', url);
    if (tag === 'object')
      e.innerHTML = '<b>fallback</b>';
    document.getElementById('box').append(e);
    made.push([tag, row[0], e, events]);
  });
});
setTimeout(function () {
  made.forEach(function (m) {
    var tag = m[0], e = m[2];
    var r = e.getBoundingClientRect();
    var fallback = tag === 'object' && e.firstChild.getBoundingClientRect().width > 0;
    var window_ = '-', read = '-';
    if (tag === 'object') {
      window_ = e.contentWindow === null ? 'wnull' : 'w';
      if (window_ === 'w') {
        read = 'readable';
        try { e.contentWindow.document.title; } catch (x) { read = x.name; }
        read = (e.contentDocument === null ? 'null,' : 'document,') + read;
      }
    }
    console.log('ROW ' + tag + ' ' + m[1] + ' ' + (m[3].join(',') || '-') + ' ' + (fallback ? 'fb' : 'nofb') + ' ' +
        Math.round(r.width) + 'x' + Math.round(r.height) + ' ' + window_ + ' ' + read);
  });
  console.log('END');
}, 2000);
</script>"""

# One object with no size, given other data each 400 ms.
SWAP = b"""<!DOCTYPE html><body style="margin:0"><div style="width:500px"><object id=o data="/i.svg?k=swap0"></object></div><script>
var other = 'http://127.0.0.1:OTHERPORT', o = document.getElementById('o'), step = 0;
var steps = [other + '/c.html?k=swap1', other + '/i.svg?k=swap2', '/c.html?k=swap3', other + '/c.html?k=swap4',
    other + '/p.png?k=swap5'];
function next() {
  var r = o.getBoundingClientRect();
  console.log('STEP ' + step + ' ' + Math.round(r.width) + 'x' + Math.round(r.height));
  if (step === steps.length) {
    console.log('END');
    return;
  }
  o.data = steps[step++];
  setTimeout(next, 400);
}
addEventListener('load', function () { setTimeout(next, 400); });
</script>"""

# The page and the documents inside read and tell each other.
EXAMPLE = b"""<!DOCTYPE html><body><div id=box></div><script>
var other = 'http://127.0.0.1:OTHERPORT', messages = [], made = [];
addEventListener('message', function (event) { messages.push(event.data + ' ' + event.origin); });
['object', 'embed', 'iframe'].forEach(function (tag) {
  ['same', 'cross'].forEach(function (where) {
    var e = document.createElement(tag), events = [];
    e.width = 80; e.height = 60;
    e.onload = function () { events.push('load'); };
    e.onerror = function () { events.push('error'); };
    var url = (where === 'cross' ? other : '') + '/c.html?k=' + tag + '-' + where;
    e.setAttribute(tag === 'object' ? 'data' : 'src', url);
    if (tag === 'object')
      e.innerHTML = '<b>fallback</b>';
    document.getElementById('box').append(e);
    made.push([tag, where, e, events]);
  });
  var picture = document.createElement(tag);
  if (tag !== 'iframe') {
    picture.setAttribute(tag === 'object' ? 'data' : 'src', other + '/p.png?k=' + tag + '-picture');
    document.getElementById('box').append(picture);
  }
});
setTimeout(function () {
  made.forEach(function (m) {
    var tag = m[0], e = m[2], r = e.getBoundingClientRect();
    var line = 'SEEN ' + tag + ' ' + m[1] + ' ' + (m[3].join(',') || '-') + ' ' + Math.round(r.width) + 'x' +
        Math.round(r.height);
    if (tag === 'object') {
      var read = 'readable';
      try { e.contentWindow.document.title; } catch (x) { read = x.name; }
      line += ' ' + (e.firstChild.getBoundingClientRect().width > 0 ? 'fb' : 'nofb') + ' ' +
          (e.contentDocument === null ? 'null' : 'document') + ' ' + read;
    }
    console.log(line);
  });
  messages.sort().forEach(function (m) { console.log('MESSAGE ' + m); });
  console.log('END');
}, 2000);
</script>"""

# A picture and an SVG document of another origin, drawn.
DRAWN = (b'<!DOCTYPE html><body style="margin:0;background:#fff">'
         b'<object data="http://127.0.0.1:OTHERPORT/p.png?k=drawn" width=40 height=40 style="vertical-align:top"></object>'
         b'<object data="http://127.0.0.1:OTHERPORT/i.svg?k=drawn" width=40 height=40 style="vertical-align:top"></object>')

DATA_PNG = "data:image/png;base64," + base64.b64encode(PNG).decode() + "#WHO"
DATA_SVG = "data:image/svg+xml," + urllib.parse.quote(SVG) + "#WHO"
DATA_HTML = "data:text/html,<p>d</p><!--WHO-->"


def query(text):
    return "&k=WHO-" + text


def rows(host):
    """The rows of one page: (name, URL with OTHER for the other origin, what an object shows, what an embed shows)."""
    png = "OTHER/p.png?"
    shown_picture = ("load nofb 80x60 wnull -", "load 80x60")
    shown_document = ("load nofb 80x60 w null,SecurityError", "load 80x60")
    failed = ("error fb wnull", "load")
    refused = ("error fb wnull", "error")
    if host == "localhost":
        return [("same-site", png + "corp=same-site" + query("same-site")) + shown_picture]
    return [
        ("png", png + query("png")) + shown_picture,
        ("svg", "OTHER/i.svg?" + query("svg")) + shown_document,
        ("html", "OTHER/c.html?" + query("html")) + shown_document,
        ("missing", "OTHER/nothing?" + query("missing")) + failed,
        ("unreachable", "http://127.0.0.1:1/?" + query("unreachable")) + failed,
        ("xfo", "OTHER/c.html?xfo=1" + query("xfo")) + failed,
        ("corp-same-origin", png + "corp=same-origin" + query("corp-same-origin")) + refused,
        ("corp-same-site", png + "corp=same-site" + query("corp-same-site")) + refused,
        ("corp-cross-origin", png + "corp=cross-origin" + query("corp-cross-origin")) + shown_picture,
        ("corp-bogus", png + "corp=bogus" + query("corp-bogus")) + shown_picture,
        ("corp-capital", png + "corp=Same-Origin" + query("corp-capital")) + shown_picture,
        ("corp-twice", png + "corp=same-origin&corp=same-origin" + query("corp-twice")) + shown_picture,
        ("corp-svg", "OTHER/i.svg?corp=same-origin" + query("corp-svg")) + shown_document,
        ("corp-html", "OTHER/c.html?corp=same-origin" + query("corp-html")) + shown_document,
        ("data-png", DATA_PNG) + shown_picture,
        ("data-svg", DATA_SVG) + shown_document,
        ("data-html", DATA_HTML) + shown_document,
    ]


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
        requests.append((self.server.server_port, self.path, self.headers.get("Sec-Fetch-Dest")))
        address = urllib.parse.urlsplit(self.path)
        arguments = urllib.parse.parse_qs(address.query)
        headers = []
        if "corp" in arguments:
            headers.append(("Cross-Origin-Resource-Policy", ", ".join(arguments["corp"])))
        if "xfo" in arguments:
            headers.append(("X-Frame-Options", "DENY"))
        html = "text/html; charset=utf-8"
        other_port = str(second.server_port).encode()
        pages = {"/table.html": TABLE, "/swap.html": SWAP, "/example.html": EXAMPLE, "/drawn.html": DRAWN}
        if address.path in pages:
            body = pages[address.path]
            if address.path == "/table.html":
                host = arguments["h"][0]
                listed = [[row[0], row[1]] for row in rows(host)]
                body = body.replace(b"ROWS", repr(listed).encode())
            self.reply(200, html, body.replace(b"OTHERPORT", other_port))
        elif address.path == "/p.png":
            self.reply(200, "image/png", PNG, headers)
        elif address.path == "/i.svg":
            self.reply(200, "image/svg+xml", SVG, headers)
        elif address.path == "/c.html":
            self.reply(200, html, CHILD, headers)
        else:
            self.reply(404, html, b"<!DOCTYPE html><title>missing</title>missing")


def check(ok, what):
    global failures
    if not ok:
        print("FAIL: " + what)
        failures += 1


first = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
second = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
for server in (first, second):
    server.daemon_threads = True
    # A browser that ends leaves connections behind; a request that went wrong shows as a missing line.
    server.handle_error = lambda request, address: None
    threading.Thread(target=server.serve_forever, daemon=True).start()


def run(mode, host, path):
    done = subprocess.run([browser, "--run", mode, "--settle-ms=6000", "--width=800", "--height=600",
                           "http://%s:%d%s" % (host, first.server_port, path)],
                          cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
    lines = done.stdout.splitlines()
    check(done.returncode == 0 and "END" in lines,
          "%s %s %s: exit %d %s %s" % (mode, host, path, done.returncode, done.stdout[-600:], done.stderr[-600:]))
    return lines


def table(mode, host):
    lines = run(mode, host, "/table.html?h=" + host)
    seen = {(fields[1], fields[2]): fields[3:] for fields in (line.split() for line in lines) if fields[:1] == ["ROW"]}
    for row in rows(host):
        for tag, want in (("object", row[2]), ("embed", row[3])):
            got = seen.get((tag, row[0]))
            if got is None:
                check(False, "%s %s %s %s: no line" % (mode, host, tag, row[0]))
                continue
            events, fallback, size, window_, read = got
            words = want.split()
            if tag == "embed":
                # A failed embed's box is not checked here.
                shown = [events] if len(words) == 1 else [events, size]
            elif len(words) == 3:
                # A failed object shows its fallback content; its size is that of the text.
                shown = [events, fallback, window_]
            else:
                shown = [events, fallback, size, window_, read]
            check(shown == words, "%s %s %s %s: %s, want %s" % (mode, host, tag, row[0], " ".join(shown), want))


def swap(mode):
    lines = run(mode, "127.0.0.1", "/swap.html")
    got = [line.split()[2] for line in lines if line.startswith("STEP ")]
    want = ["20x20", "300x150", "20x20", "300x150", "300x150", "20x20"]
    check(got == want, "%s swap: %s, want %s" % (mode, got, want))


def example(mode):
    requests.clear()
    lines = run(mode, "127.0.0.1", "/example.html")
    seen = sorted(line for line in lines if line.startswith("SEEN "))
    want = ["SEEN embed cross load 80x60",
            "SEEN embed same load 80x60",
            "SEEN iframe cross load 84x64",
            "SEEN iframe same load 84x64",
            "SEEN object cross load 80x60 nofb null SecurityError",
            "SEEN object same load 80x60 nofb document readable"]
    check(seen == want, "%s example: %s" % (mode, seen))

    near = "http://127.0.0.1:%d" % first.server_port
    far = "http://127.0.0.1:%d" % second.server_port
    want = []
    for tag in ("embed", "iframe", "object"):
        want.append("MESSAGE child SecurityError %s-cross %s" % (tag, far))
        want.append("MESSAGE child readable %s-same %s" % (tag, near))
    messages = sorted(line for line in lines if line.startswith("MESSAGE "))
    check(messages == sorted(want), "%s messages: %s" % (mode, messages))

    fetched = {}
    for port, path, destination in requests:
        key = urllib.parse.parse_qs(urllib.parse.urlsplit(path).query).get("k")
        if key is not None:
            fetched.setdefault(key[0], []).append(destination)
    for tag in ("object", "embed", "iframe"):
        for where in ("same", "cross", "picture"):
            if tag == "iframe" and where == "picture":
                continue
            key = "%s-%s" % (tag, where)
            check(fetched.get(key) == [tag], "%s %s: requests %s" % (mode, key, fetched.get(key)))


def drawn():
    picture = "%s/drawn.ppm" % work
    done = subprocess.run([browser, "--render", "--async", "--width=100", "--height=80", "--output=" + picture,
                           "http://127.0.0.1:%d/drawn.html" % first.server_port],
                          cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
    check(done.returncode == 0, "drawn: exit %d %s" % (done.returncode, done.stderr[-600:]))
    if done.returncode != 0:
        return
    with open(picture, "rb") as file:
        assert file.readline().strip() == b"P6"
        width, height = map(int, file.readline().split())
        file.readline()
        data = file.read()
    # A point of each: the picture fills its box, the SVG document draws its own 20x20 at the box's corner.
    for x, want in ((10, (255, 0, 0)), (50, (0, 128, 0))):
        at = (10 * width + x) * 3
        got = tuple(data[at:at + 3])
        check(got == want, "drawn pixel %d: %s, want %s" % (x, got, want))


for mode in ("--async", "--threads"):
    table(mode, "127.0.0.1")
    table(mode, "localhost")
    swap(mode)
    example(mode)
drawn()

first.shutdown()
second.shutdown()
print("browser-object-foreign-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
