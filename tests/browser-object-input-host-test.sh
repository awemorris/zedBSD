#!/bin/sh
# Checks on the Linux host that the HTML document an <object> or <embed> shows
# is used as an <iframe>'s is: the pointer, the wheel, a tap and the keys reach
# it, Tab goes through it, it is drawn again as it changes, its observers are
# called and a frame inside it works too; an element that shows a picture or no
# document takes the input itself.
# Last line: browser-object-input-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-object-input-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
name=browser-object-input-host-test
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
import re
import struct
import subprocess
import sys
import threading
import urllib.parse
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

work, browser = sys.argv[1], sys.argv[2]
failures = 0
TAGS = ("iframe", "object", "embed")


def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 20, 20, 8, 2, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress((b"\x00" + b"\xff\x00\x00" * 20) * 20)) + chunk(b"IEND", b""))

# The document inside, which says what reaches it: a button, a field and a link, in a page longer than its box.
EVENTS = b"""<!DOCTYPE html><body style="margin:0;height:2000px">
<button id=b style="position:absolute;left:10px;top:10px;width:80px;height:30px">b</button>
<input id=i style="position:absolute;left:10px;top:50px;width:80px;height:20px">
<a id=a href="#x" style="position:absolute;left:10px;top:80px">link</a>
<script>
var n = new URLSearchParams(location.search).get('n');
function L(s) { console.log(n + ' ' + s); }
['pointerdown', 'mousedown', 'click', 'wheel', 'touchstart', 'keydown', 'input', 'focus', 'blur', 'scroll'].forEach(function (t) {
  addEventListener(t, function (e) {
    L(t + ' ' + (e.target.id || e.target.nodeName || 'win') + (e.clientX !== undefined ? ' ' + e.clientX + ',' + e.clientY : ''));
  }, true);
});
L('ready');
</script>"""

# The document inside whose picture changes: a box that turns blue, a field, a select and a box below the fold.
PAINT = b"""<!DOCTYPE html><body style="margin:0;background:#0f0;height:1000px">
<div id=t style="position:absolute;left:60px;top:0;width:20px;height:20px;background:red"></div>
<input id=i style="position:absolute;left:30px;top:30px;width:90px;height:20px;border:0;padding:0;background:#fff;outline:0">
<select id=s style="position:absolute;left:0;top:60px;width:60px"><option>a<option>b</select>
<div id=far style="position:absolute;top:130px;left:0;width:5px;height:5px"></div>
<script>
setTimeout(function () { t.style.background = '#00f'; }, 500);
new IntersectionObserver(function (e) { console.log('IO ' + e[0].isIntersecting + ' ' + Math.round(scrollY)); }).observe(far);
i.oninput = function () { console.log('v ' + i.value); };
s.onchange = function () { console.log('sel ' + s.value); };
addEventListener('scroll', function () { console.log('SCROLL ' + Math.round(scrollY)); });
</script>"""

# A document inside that holds a frame of its own.
NESTED = b"""<!DOCTYPE html><body style="margin:0;background:#0f0">
<iframe src="/inner.html" style="position:absolute;left:0;top:30px;width:100px;height:60px;border:0"></iframe>"""
INNER = b"""<!DOCTYPE html><body style="margin:0;background:#f0f">
<input id=i style="position:absolute;left:0;top:0;width:60px;height:20px;border:0;padding:0;outline:0">
<script>
i.oninput = function () { console.log('in ' + i.value); };
setTimeout(function () { document.body.style.background = '#000'; }, 700);
</script>"""

# What the page around the elements hears, and which element it says has the focus when its window loses it.
WATCH = (b"<script>['pointerdown', 'mousedown', 'click', 'wheel', 'keydown', 'focus', 'blur', 'scroll'].forEach(function (t) {"
         b"addEventListener(t, function (e) { console.log('TOP ' + t + ' ' + (e.target.id || e.target.nodeName || 'win')); },"
         b" true); }); addEventListener('blur', function () { setTimeout(function () {"
         b" console.log('AE ' + (document.activeElement || {}).id); }, 0); });</script>")


def element(tag, url, left, extra=""):
    attribute = "data" if tag == "object" else "src"
    return ('<%s id=%s %s="%s" type="text/html" style="position:absolute;left:%dpx;top:0;width:150px;height:120px;border:0"%s>'
            '</%s>' % (tag, tag, attribute, url, left, extra, tag)).encode()


def page(cross, tags, child):
    """An outer page with the elements side by side, each showing the child."""
    other = "http://127.0.0.1:%d" % second.server_port if cross else ""
    body = b'<!DOCTYPE html><body style="margin:0;height:1500px">'
    for index, tag in enumerate(tags):
        body += element(tag, "%s/%s?n=%s" % (other, child, tag), index * 200)
    return body + WATCH


class Handler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def reply(self, status, kind, body):
        self.send_response(status)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        address = urllib.parse.urlsplit(self.path)
        arguments = urllib.parse.parse_qs(address.query)
        html = "text/html; charset=utf-8"
        if address.path == "/page.html":
            cross = arguments["cross"][0] == "1"
            self.reply(200, html, page(cross, arguments["tags"][0].split(","), arguments["child"][0]))
        elif address.path == "/picture.html":
            tag = arguments["tag"][0]
            attribute = "data" if tag == "object" else "src"
            source = arguments["source"][0]
            body = ('<!DOCTYPE html><body style="margin:0"><%s id=%s %s="%s" width=150 height=120><b style="display:block;'
                    'height:100px">fallback</b></%s>' % (tag, tag, attribute, source, tag)).encode()
            self.reply(200, html, body + WATCH)
        elif address.path == "/events.html":
            self.reply(200, html, EVENTS)
        elif address.path == "/paint.html":
            self.reply(200, html, PAINT)
        elif address.path == "/nested.html":
            self.reply(200, html, NESTED)
        elif address.path == "/inner.html":
            self.reply(200, html, INNER)
        elif address.path == "/p.png":
            self.reply(200, "image/png", PNG)
        elif address.path == "/x.zip":
            self.reply(200, "application/zip", b"PK\x05\x06" + bytes(18))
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


def run(mode, path, steps="", output=None):
    command = [browser, "--run", mode, "--settle-ms=2000", "--width=800", "--height=600"]
    if steps:
        command.append("--steps=" + steps)
    if output:
        command.append("--output=" + output)
    command.append("http://127.0.0.1:%d%s" % (first.server_port, path))
    done = subprocess.run(command, cwd=work, capture_output=True, text=True, errors="replace", timeout=90)
    check(done.returncode == 0, "%s %s: exit %d %s" % (mode, path, done.returncode, done.stderr[-600:]))
    return [line for line in done.stdout.splitlines() if not line.startswith("ZRUN ")]


def named(lines, tag):
    """What the document inside said and what the page said, each in its order, with the element's name taken out."""
    inside = [re.sub(r"\b%s\b" % tag, "X", line) for line in lines if line.startswith(tag + " ")]
    outside = [re.sub(r"\b%s\b" % tag, "X", line) for line in lines if line.startswith(("TOP ", "AE "))]
    return inside, outside


def events_of(mode, cross, tag):
    lines = run(mode, "/page.html?cross=%d&tags=%s&child=events.html" % (cross, tag),
                "click:20,20;click:20,60;key:z;touch:3,20,88,down;touch:3,20,88,up;tap:3,20,88;wheel:100,100,60")
    return named(lines, tag)


def events():
    reference = events_of("--async", False, "iframe")
    inside, outside = reference
    for wanted in ("pointerdown b 20,20", "mousedown b 20,20", "click b 20,20", "mousedown i 20,60", "keydown i",
                   "input i", "pointerdown a", "click a", "wheel", "scroll"):
        check(any(line.startswith("X " + wanted) for line in inside), "iframe reference: no %s in %s" % (wanted, inside))
    check("AE X" in outside and "TOP mousedown X" not in outside, "iframe reference outside: %s" % outside)
    for mode in ("--async", "--threads"):
        for cross in (False, True):
            for tag in TAGS:
                if tag == "iframe" and (mode, cross) != ("--async", True):
                    continue
                got = events_of(mode, cross, tag)
                where = "%s %s %s" % (mode, "cross" if cross else "same", tag)
                check(got[0] == reference[0], "%s inside: %s, want %s" % (where, got[0], reference[0]))
                check(got[1] == reference[1], "%s outside: %s, want %s" % (where, got[1], reference[1]))


def tabs(mode, cross):
    lines = run(mode, "/page.html?cross=%d&tags=iframe,object,embed&child=events.html" % cross, ";".join(["key:Tab"] * 10))
    focused = [(line.split()[0], line.split()[2]) for line in lines
               if line.split()[0] in TAGS and line.split()[1] == "focus" and line.split()[2] in ("b", "i", "a")]
    want = [(tag, which) for tag in TAGS for which in ("b", "i", "a")]
    where = "%s %s tab" % (mode, "cross" if cross else "same")
    check(focused[:9] == want, "%s: %s" % (where, focused))
    between = []
    inside = False
    for line in lines:
        if line.startswith("iframe focus b"):
            inside = True
        if line.startswith("embed focus a"):
            inside = False
        if inside and line in ("TOP focus win", "TOP blur win"):
            between.append(line)
    check(between == [], "%s: the page's window hears %s on the way" % (where, between))


def pictures():
    """A picture, a fallback content or an empty box takes the input itself."""
    for tag, source in (("object", "/p.png"), ("embed", "/p.png"), ("object", "/x.zip"), ("embed", "/x.zip")):
        lines = run("--async", "/picture.html?tag=%s&source=%s" % (tag, source), "click:20,20")
        wanted = "TOP click B" if (tag, source) == ("object", "/x.zip") else "TOP click " + tag
        check(wanted in lines, "%s %s: no %s in %s" % (tag, source, wanted, lines))


def ppm(path):
    with open(path, "rb") as file:
        assert file.readline().strip() == b"P6"
        width, height = map(int, file.readline().split())
        file.readline()
        data = file.read()
    return lambda x, y: tuple(data[(y * width + x) * 3:(y * width + x) * 3 + 3])


def drawn(mode, cross, tag, child, steps):
    output = "%s/%s-%d-%s.ppm" % (work, mode.strip("-"), cross, tag)
    lines = run(mode, "/page.html?cross=%d&tags=%s&child=%s" % (cross, tag, child), steps, output)
    return lines, ppm(output)


def dark(pixel, left, top, right, bottom):
    return sum(1 for y in range(top, bottom) for x in range(left, right) if sum(pixel(x, y)) < 200)


def paint(mode, cross, tag):
    where = "%s %s %s" % (mode, "cross" if cross else "same", tag)

    lines, pixel = drawn(mode, cross, tag, "paint.html", "")
    check(pixel(70, 10) == (0, 0, 255), "%s turned: %s, want blue" % (where, pixel(70, 10)))

    lines, pixel = drawn(mode, cross, tag, "paint.html", "click:100,40;" + ";".join(["key:w"] * 6))
    check("v wwwwww" in lines, "%s typed: %s" % (where, [line for line in lines if line.startswith("v ")]))
    count = dark(pixel, 30, 30, 120, 50)
    check(count > 40, "%s typed: %d dark points in the field" % (where, count))

    lines, pixel = drawn(mode, cross, tag, "paint.html", "wheel:100,100,60")
    check("SCROLL 60" in lines, "%s wheel: %s" % (where, [line for line in lines if line.startswith("SCROLL")]))
    check("IO false 0" in lines and "IO true 60" in lines,
          "%s observer: %s" % (where, [line for line in lines if line.startswith("IO ")]))
    check(pixel(70, 10) == (0, 255, 0), "%s wheel: %s, want green" % (where, pixel(70, 10)))
    moved = [line for line in lines if line.startswith(("TOP scroll", "TOP wheel"))]
    check(moved == [], "%s wheel: the page hears %s" % (where, moved))

    lines, pixel = drawn(mode, cross, tag, "paint.html", "click:20,70;key:ArrowDown;key:Enter")
    check("sel b" in lines, "%s select: %s" % (where, [line for line in lines if line.startswith("sel")]))

    lines, pixel = drawn(mode, cross, tag, "nested.html", "click:20,40;key:w")
    check("in w" in lines, "%s nested: %s" % (where, lines))
    check(pixel(80, 80) == (0, 0, 0), "%s nested: %s, want black" % (where, pixel(80, 80)))


events()
for mode in ("--async", "--threads"):
    for cross in (False, True):
        tabs(mode, cross)
        for tag in TAGS:
            paint(mode, cross, tag)
pictures()

first.shutdown()
second.shutdown()
print("browser-object-input-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
