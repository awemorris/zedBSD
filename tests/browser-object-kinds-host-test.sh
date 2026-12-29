#!/bin/sh
# Checks on the Linux host what an <object> or <embed> shows of each type of
# response (text, sound, video and what cannot be shown), the events it hears,
# the size of its box, and that an <embed> with a source keeps its room.  The
# expected values are Chromium's, except that an embed of a picture that cannot
# be read keeps a box of 300 by 150 and that an attachment's object hears error.
# Last line: browser-object-kinds-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-kinds-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-object-kinds-host-test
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
import io
import struct
import subprocess
import sys
import threading
import time
import urllib.parse
import wave
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 20, 20, 8, 2, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress((b"\x00" + b"\xff\x00\x00" * 20) * 20)) + chunk(b"IEND", b""))


def silence():
    """A tenth of a second of silence, 8000 Hz, 16 bit."""
    out = io.BytesIO()
    with wave.open(out, "wb") as file:
        file.setnchannels(1)
        file.setsampwidth(2)
        file.setframerate(8000)
        file.writeframes(b"\0\0" * 800)
    return out.getvalue()


# path: (status, type, body)
FILES = {
    "/t.txt": (200, "text/plain", b"hello"),
    "/j.json": (200, "application/json", b'{"a":1}'),
    "/s.wav": (200, "audio/x-wav", silence()),
    "/v.webm": (200, "video/webm", b"\x1aE\xdf\xa3"),
    "/x.zip": (200, "application/zip", b"PK\x05\x06" + bytes(18)),
    "/x.bin": (200, "application/octet-stream", b"x\0y"),
    "/bad.png": (200, "image/png", b"notpng"),
    "/p.png": (200, "image/png", PNG),
    "/c.html": (200, "text/html; charset=utf-8", b"<!DOCTYPE html><title>child</title><body>child"),
    "/nothing": (404, "text/html", b"<!DOCTYPE html>missing"),
}

# One object and one embed for each row, sized or not.
TABLE = b"""<!DOCTYPE html><meta charset=utf-8><body><div id=box></div><script>
var rows = ROWS, sized = SIZED, other = 'ORIGIN', made = [];
['object', 'embed'].forEach(function (tag) {
  rows.forEach(function (row) {
    var e = document.createElement(tag), events = [];
    if (sized) { e.width = 80; e.height = 60; }
    e.onload = function () { events.push('load'); };
    e.onerror = function () { events.push('error'); };
    var url = row[1].replace('OTHER', other).replace('WHO', tag);
    e.setAttribute(tag === 'object' ? 'data' : 'src', url);
    if (tag === 'object')
      e.innerHTML = '<b>fallback</b>';
    var div = document.createElement('div');
    div.append(e);
    document.getElementById('box').append(div);
    made.push([tag, row[0], e, events]);
  });
});
setTimeout(function () {
  made.forEach(function (m) {
    var tag = m[0], e = m[2], r = e.getBoundingClientRect();
    var line = 'ROW ' + tag + ' ' + m[1] + ' ' + (m[3].join(',') || '-') + ' ' + Math.round(r.width) + 'x' +
        Math.round(r.height);
    if (tag === 'object') {
      var seen = '-';
      var d = e.contentDocument;
      if (d !== null) {
        seen = d.contentType;
        if (d.contentType === 'text/plain' || d.contentType === 'application/json')
          seen += ':' + d.body.textContent.trim();
      }
      line += ' ' + (e.firstChild.getBoundingClientRect().width > 0 ? 'fb' : 'nofb') + ' ' +
          (e.contentWindow === null ? 'wnull' : 'w') + ' ' + seen;
    }
    console.log(line);
  });
  console.log('END');
}, 2500);
</script>"""

# The boxes of embeds in other states.
STATES = b"""<!DOCTYPE html><body><div><embed id=none></div><div><embed id=empty src=""></div>
<div><embed id=removed src="/t.txt?k=removed"></div><div><embed id=slow src="/slow"></div>
<div><embed id=swap src="/x.zip?k=swap"></div><div><embed id=png src="/p.png?k=png"></div>
<div><embed id=narrow src="/x.zip?k=narrow" style="width:40px"></div>
<div><embed id=gone src="/t.txt?k=gone" style="display:none"></div>
<div><object data="/c.html?k=outer"><embed id=inner src="/t.txt?k=inner"></object></div><script>
function size(id) {
  var r = document.getElementById(id).getBoundingClientRect();
  return Math.round(r.width) + 'x' + Math.round(r.height);
}
var swapped = [];
setTimeout(function () {
  console.log('STATE slow ' + size('slow'));
  document.getElementById('removed').removeAttribute('src');
  var swap = document.getElementById('swap');
  swap.onload = function () { swapped.push('load'); };
  swap.setAttribute('src', '/p.png?k=swapped');
}, 500);
setTimeout(function () {
  ['none', 'empty', 'removed', 'png', 'narrow', 'gone', 'inner'].forEach(function (id) {
    console.log('STATE ' + id + ' ' + size(id));
  });
  console.log('STATE swap ' + size('swap') + ' ' + (swapped.join(',') || '-'));
  console.log('END');
}, 2500);
</script>"""

# An embed that cannot show its source takes the room of one that can.
ORDER = b"""<!DOCTYPE html><body><div><embed src="/t.txt?k=first"><embed src="SECOND"></div><p id=p>after</p><script>
setTimeout(function () { console.log('ORDER ' + document.getElementById('p').offsetTop); console.log('END'); }, 2000);
</script>"""

# A policy that refuses frames refuses a text as it does an HTML document.
POLICY = b"""<!DOCTYPE html><body><script>
var made = [];
['/t.txt', '/c.html'].forEach(function (url) {
  var e = document.createElement('object'), events = [];
  e.onload = function () { events.push('load'); };
  e.onerror = function () { events.push('error'); };
  e.data = url;
  document.body.append(e);
  made.push([url, events]);
});
setTimeout(function () {
  made.forEach(function (m) { console.log('POLICY ' + m[0] + ' ' + (m[1].join(',') || '-')); });
  console.log('END');
}, 2000);
</script>"""

DRAWN = (b'<!DOCTYPE html><body style="margin:0;background:#fff">'
         b'<embed src="/p.png?k=drawn" style="vertical-align:top">')


def rows(cross, sized):
    """(name, URL with OTHER for the origin, what an object shows, what an embed shows)."""
    room = "80x60" if sized else "300x150"
    picture = "80x60" if sized else "20x20"
    listed = []

    def shown(name, path, kind):
        listed.append((name, "OTHER" + path + "?k=WHO-" + name,
                       "load %s nofb w %s" % (room, "-" if cross else kind), "load " + room))

    def failed(name, url, embed):
        listed.append((name, url, "error fb wnull", (embed + " " + room).strip()))

    shown("text", "/t.txt", "text/plain:hello")
    shown("json", "/j.json", 'application/json:{"a":1}')
    shown("sound", "/s.wav", "audio/x-wav")
    shown("video", "/v.webm", "video/webm")
    failed("zip", "OTHER/x.zip?k=WHO-zip", "-")
    failed("octet", "OTHER/x.bin?k=WHO-octet", "-")
    failed("bad-png", "OTHER/bad.png?k=WHO-bad", "error")
    failed("missing", "OTHER/nothing?k=WHO-missing", "load")
    failed("xfo", "OTHER/c.html?xfo=1&k=WHO-xfo", "load")
    failed("attach-html", "OTHER/c.html?attach=1&k=WHO-attach-html", "-")
    failed("attach-text", "OTHER/t.txt?attach=1&k=WHO-attach-text", "-")
    listed.append(("attach-png", "OTHER/p.png?attach=1&k=WHO-attach-png",
                   "load %s nofb wnull -" % picture, "load " + picture))
    if cross:
        failed("unreachable", "http://127.0.0.1:1/?k=WHO-unreachable", "load")
        failed("corp", "OTHER/p.png?corp=same-origin&k=WHO-corp", "error")
    return listed


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def reply(self, status, kind, body, headers=()):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        for name, value in headers:
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        arguments = urllib.parse.parse_qs(address.query)
        headers = []
        if "corp" in arguments:
            headers.append(("Cross-Origin-Resource-Policy", arguments["corp"][0]))
        if "xfo" in arguments:
            headers.append(("X-Frame-Options", "DENY"))
        if "attach" in arguments:
            headers.append(("Content-Disposition", "attachment"))
        html = "text/html; charset=utf-8"
        if address.path == "/table.html":
            cross = arguments["cross"][0] == "1"
            sized = arguments["sized"][0] == "1"
            other = "http://127.0.0.1:%d" % second.server_port if cross else ""
            listed = [[row[0], row[1]] for row in rows(cross, sized)]
            body = TABLE.replace(b"ROWS", repr(listed).encode()).replace(b"SIZED", b"true" if sized else b"false")
            self.reply(200, html, body.replace(b"ORIGIN", other.encode()))
        elif address.path == "/states.html":
            self.reply(200, html, STATES)
        elif address.path == "/order.html":
            self.reply(200, html, ORDER.replace(b"SECOND", arguments["second"][0].encode()))
        elif address.path == "/policy.html":
            self.reply(200, html, POLICY, [("Content-Security-Policy", "frame-src 'none'; object-src 'self'")])
        elif address.path == "/drawn.html":
            self.reply(200, html, DRAWN)
        elif address.path == "/slow":
            time.sleep(2)
            self.reply(200, "text/plain", b"late")
        elif address.path in FILES:
            status, kind, body = FILES[address.path]
            self.reply(status, kind, body, headers)
        else:
            self.reply(404, html, b"<!DOCTYPE html>missing")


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


def run(mode, path):
    done = subprocess.run([browser, "--run", mode, "--settle-ms=6000", "--width=800", "--height=600",
                           "http://127.0.0.1:%d%s" % (first.server_port, path)],
                          cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
    lines = done.stdout.splitlines()
    check(done.returncode == 0 and "END" in lines,
          "%s %s: exit %d %s %s" % (mode, path, done.returncode, done.stdout[-600:], done.stderr[-600:]))
    return lines


def table(mode, cross, sized):
    where = "%s %s %s" % (mode, "cross" if cross else "same", "sized" if sized else "unsized")
    lines = run(mode, "/table.html?cross=%d&sized=%d" % (cross, sized))
    seen = {}
    for line in lines:
        fields = line.split(" ", 3)
        if fields[0] == "ROW":
            seen[(fields[1], fields[2])] = fields[3].split()
    for row in rows(cross, sized):
        for tag, want in (("object", row[2]), ("embed", row[3])):
            got = seen.get((tag, row[0]))
            if got is None:
                check(False, "%s %s %s: no line" % (where, tag, row[0]))
                continue
            words = want.split()
            if tag == "object" and words[0] == "error":
                # A failed object shows its fallback content, whose size is that of the text.
                got = [got[0], got[2], got[3]]
            check(got == words, "%s %s %s: %s, want %s" % (where, tag, row[0], " ".join(got), want))


def states(mode):
    lines = run(mode, "/states.html")
    got = {line.split()[1]: " ".join(line.split()[2:]) for line in lines if line.startswith("STATE ")}
    want = {"slow": "300x150", "none": "0x0", "empty": "0x0", "removed": "0x0", "swap": "20x20 load",
            "png": "20x20", "narrow": "40x150", "gone": "0x0", "inner": "0x0"}
    for key, value in want.items():
        check(got.get(key) == value, "%s state %s: %s, want %s" % (mode, key, got.get(key), value))


def order(mode):
    tops = []
    for second_source in ("/x.zip?k=second", "/c.html?k=second"):
        lines = run(mode, "/order.html?second=" + urllib.parse.quote(second_source, safe=""))
        tops.append([line.split()[1] for line in lines if line.startswith("ORDER ")])
    check(tops[0] == tops[1] and len(tops[0]) == 1, "%s order: %s" % (mode, tops))


def policy(mode):
    lines = run(mode, "/policy.html")
    got = [line for line in lines if line.startswith("POLICY ")]
    check(got == ["POLICY /t.txt error", "POLICY /c.html error"], "%s policy: %s" % (mode, got))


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
    at = (10 * width + 10) * 3
    got = tuple(data[at:at + 3])
    check(got == (255, 0, 0), "drawn: %s, want (255, 0, 0)" % (got,))


for mode in ("--async", "--threads"):
    for cross in (False, True):
        for sized in (True, False):
            table(mode, cross, sized)
    states(mode)
    order(mode)
    policy(mode)
drawn()

first.shutdown()
second.shutdown()
print("browser-object-kinds-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
