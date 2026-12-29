#!/bin/sh
# Checks on the Linux host that web fonts keep appearing however many a page
# goes through: style sheets and FontFace objects replaced three hundred times
# (past the text system's slot limits), in bounded memory; a font taken away
# and put back within what the page keeps is not fetched again, one let go is
# fetched again; a font whose slot is needed while many are in use is opened
# once the ones taken away give theirs up; fonts of a hidden iframe, canvas
# text and the glyph shapes stay right.
#   --run --async and --run --threads, --render
# Last line: browser-font-release-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-release-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
case "$browser" in
/*) ;;
*) browser="$root/$browser" ;;
esac
work=${1:-$root/build/tmp/browser-font-release}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-release-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, subprocess, sys, tempfile, threading
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib.tables.DefaultTable import DefaultTable

work, browser = sys.argv[1], sys.argv[2]

# A font whose "i" is 1000 units wide (400px for ten at 40px, unlike any
# fallback): a full box, or a box only in its lower half.
def font(path, height, padding):
    pen = TTGlyphPen(None)
    pen.moveTo((50, 0))
    pen.lineTo((50, height))
    pen.lineTo((950, height))
    pen.lineTo((950, 0))
    pen.closePath()
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "space", "i"])
    builder.setupCharacterMap({32: "space", 105: "i"})
    builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "i": pen.glyph()})
    builder.setupHorizontalMetrics({".notdef": (500, 0), "space": (300, 0), "i": (1000, 50)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Face", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    if padding:
        table = DefaultTable("PAD ")
        table.data = bytes(padding)
        builder.font["PAD "] = table
    builder.font.save(os.path.join(work, path))

font("big.ttf", 700, 700000)
font("low.ttf", 300, 700000)
font("small.ttf", 700, 0)

HEAD = (
    '<!DOCTYPE html><meta charset="utf-8">'
    '<body style="margin:0"><span id="t" style="font:40px/1 W,monospace">iiiiiiiiii</span><script>\n'
    'var t = document.getElementById("t");\n'
    'function L(x) { console.log("@" + x); }\n'
    'function wait(ms) { return new Promise(function (r) { setTimeout(r, ms); }); }\n'
    'function W() { return Math.round(t.getBoundingClientRect().width); }\n'
    'function sheet(family, url) { var s = document.createElement("style"); '
    's.textContent = "@font-face{font-family:" + family + ";src:url(" + url + ")}"; document.head.appendChild(s); return s; }\n'
)

# Replaces the one font N times: by a style sheet, by a FontFace added and
# then taken away, or by a FontFace loaded before it is added.
CYCLE = HEAD + """
var N = +location.hash.slice(1).split("/")[0], how = location.hash.split("/")[1];
var canvas = document.createElement("canvas"), c = canvas.getContext("2d");
(async function () {
  var fallback = W(), bad = 0, first = -1;
  for (var i = 0; i < N; i++) {
    var s = null, f = null;
    if (how == "css") s = sheet("W", "big.ttf?" + i);
    else {
      f = new FontFace("W", "url(big.ttf?" + i + ")");
      if (how == "load") await f.load();
      document.fonts.add(f);
    }
    var ok = false;
    try { ok = (await document.fonts.load("40px W")).length > 0; } catch (e) {}
    c.font = "40px W";
    var w = W(), m = Math.round(c.measureText("iiiiiiiiii").width);
    if (w != 400 || m != 400) { bad++; if (first < 0) first = i; }
    if (s) s.remove(); else document.fonts.delete(f);
    if (W() != fallback) { bad++; if (first < 0) first = i; }
    await wait(0);
  }
  L("bad " + bad + " first " + first);
})();
</script></body>"""

# One sheet put in and taken out a hundred times: fetched once.
TOGGLE = HEAD + """
(async function () {
  var fallback = W(), bad = 0, s = sheet("W", "big.ttf?toggle");
  await document.fonts.load("40px W");
  for (var i = 0; i < 100; i++) {
    s.remove(); if (W() != fallback) bad++;
    document.head.appendChild(s); if (W() != 400) bad++;
    if (i % 10 == 0) await wait(0);
  }
  L("bad " + bad);
})();
</script></body>"""

# Twenty-five fonts of 700 KB taken away, past the 16 MiB kept: the first one
# put back is fetched again and shows, the last one is still there.
RETURN = HEAD + """
(async function () {
  var sheets = [], bad = 0;
  for (var i = 0; i < 25; i++) {
    sheets[i] = sheet("W", "big.ttf?back" + i);
    await document.fonts.load("40px W");
    if (W() != 400) bad++;
    sheets[i].remove(); W(); await wait(0);
  }
  document.head.appendChild(sheets[24]); await document.fonts.load("40px W"); L("last " + W());
  sheets[24].remove(); W(); await wait(0);
  document.head.appendChild(sheets[0]); W(); await document.fonts.load("40px W"); L("first " + W());
  L("bad " + bad);
})();
</script></body>"""

# A FontFace of a buffer and one of a URL taken away, many fonts gone through,
# then added back: both show again.
AGAIN = HEAD + """
(async function () {
  var bytes = await (await fetch("low.ttf?buffer")).arrayBuffer();
  var a = new FontFace("W", bytes), u = new FontFace("W", "url(big.ttf?url)"), bad = 0;
  for (var f of [a, u]) {
    document.fonts.add(f); await document.fonts.load("40px W"); L("first " + W());
    document.fonts.delete(f); W(); await wait(0);
  }
  for (var i = 0; i < 100; i++) {
    var o = new FontFace("W", "url(big.ttf?mid" + i + ")");
    document.fonts.add(o); await document.fonts.load("40px W");
    if (W() != 400) bad++;
    document.fonts.delete(o); W(); await wait(0);
  }
  for (var f of [a, u]) {
    document.fonts.add(f); W(); await document.fonts.load("40px W"); L("back " + W() + " " + f.status);
    document.fonts.delete(f); W(); await wait(0);
  }
  L("bad " + bad);
})();
</script></body>"""

# 190 script fonts in use, forty taken away, thirty more: the new ones find
# the slots the taken ones give up.
CROWD = HEAD + """
(async function () {
  var faces = [], bad = 0, i;
  function span(i) {
    var s = document.createElement("span");
    s.style.cssText = "font:10px F" + i + ",monospace; display:inline-block";
    s.textContent = "iiiiiiiiii";
    document.body.appendChild(s);
    return s;
  }
  async function add(i) {
    var f = new FontFace("F" + i, "url(small.ttf?" + i + ")");
    document.fonts.add(f); faces[i] = f;
    await document.fonts.load("10px F" + i);
  }
  var spans = [];
  for (i = 0; i < 190; i++) { spans[i] = span(i); await add(i); }
  t.getBoundingClientRect();
  for (i = 0; i < 40; i++) { document.fonts.delete(faces[i]); spans[i].remove(); }
  t.getBoundingClientRect(); await wait(0);
  for (i = 190; i < 220; i++) { spans[i] = span(i); await add(i); }
  await wait(100);
  for (i = 40; i < 220; i++) if (Math.round(spans[i].getBoundingClientRect().width) != 100) bad++;
  L("bad " + bad);
})();
</script></body>"""

# A hidden iframe's font stays right while the page goes through others.
FRAME = HEAD + """
(async function () {
  var frame = document.createElement("iframe");
  frame.srcdoc = '<style>@font-face{font-family:H;src:url(big.ttf?frame)}</style>' +
    '<body style="margin:0"><span id="x" style="font:40px H,monospace">iiiiiiiiii</span></body>';
  document.body.appendChild(frame);
  await wait(300);
  var x = frame.contentDocument.getElementById("x"), bad = 0;
  L("frame " + Math.round(x.getBoundingClientRect().width));
  frame.style.display = "none";
  for (var i = 0; i < 100; i++) {
    var s = sheet("W", "big.ttf?around" + i);
    await document.fonts.load("40px W");
    if (W() != 400) bad++;
    s.remove(); W(); await wait(0);
  }
  frame.style.display = "";
  await wait(100);
  L("frame " + Math.round(x.getBoundingClientRect().width));
  L("bad " + bad);
})();
</script></body>"""

# The page painted after N replacements shows the glyphs of the font left,
# not those of one that had the slot before.
SHAPE = HEAD + """
(async function () {
  var N = +location.hash.slice(1);
  for (var i = 0; i < N; i++) {
    var s = sheet("W", (i % 2 ? "low" : "big") + ".ttf?shape" + i);
    await document.fonts.load("40px W"); W();
    s.remove(); W(); await wait(0);
  }
  sheet("W", "low.ttf?last");
  await document.fonts.load("40px W");
  L("width " + W());
})();
</script></body>"""

PAGES = {"cycle": CYCLE, "toggle": TOGGLE, "return": RETURN, "again": AGAIN, "crowd": CROWD, "frame": FRAME, "shape": SHAPE}
for name, text in PAGES.items():
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write(text)

lock = threading.Lock()
requests = []

class Handler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        with lock:
            requests.append(self.path)
        try:
            super().do_GET()
        except Exception:
            pass

class Server(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

server = Server(("127.0.0.1", 0), functools.partial(Handler, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()

# Runs the browser on a page: its "@" lines, its exit status, its largest
# resident size in MiB, and the requests the server saw.
def run(page, fragment, mode, output=None):
    url = "http://127.0.0.1:%d/%s.html%s" % (server.server_address[1], page, fragment)
    with lock:
        start = len(requests)
    if output:
        command = [browser, "--render", "--output=" + output, "--width=500", "--height=60", "--settle-ms=60000", url]
    else:
        command = [browser, "--run", mode, "--width=1000", "--height=200", "--settle-ms=60000", url]
    with tempfile.TemporaryFile(dir=work) as log:
        child = subprocess.Popen(command, cwd=work, stdout=log, stderr=log)
        timer = threading.Timer(240, child.kill)
        timer.start()
        _, status, usage = os.wait4(child.pid, 0)
        timer.cancel()
        child.returncode = os.waitstatus_to_exitcode(status)
        log.seek(0)
        lines = [line[line.index("@") + 1:] for line in log.read().decode(errors="replace").splitlines() if "@" in line]
    with lock:
        seen = requests[start:]
    return lines, child.returncode, usage.ru_maxrss // 1024, seen

failed = 0

def report(label, bad):
    global failed
    print("%s %s %s" % ("FAIL" if bad else "ok  ", label, "; ".join(bad)), flush=True)
    failed += 1 if bad else 0

def check(page, fragment, mode, want, wanted_requests=None):
    lines, status, rss, seen = run(page, fragment, mode)
    bad = []
    if status != 0:
        bad.append("exit %d" % status)
    if lines != want:
        bad.append("got=%r want=%r" % (lines, want))
    for path, count in (wanted_requests or {}).items():
        actual = sum(1 for p in seen if p == path)
        if actual != count:
            bad.append("req %s=%d want %d" % (path, actual, count))
    report("%s%s %s" % (page, fragment, mode), bad)
    return rss

for mode in ("--async", "--threads"):
    for how in ("css", "js", "load"):
        few = check("cycle", "#30/" + how, mode, ["bad 0 first -1"])
        many = check("cycle", "#300/" + how, mode, ["bad 0 first -1"])
        report("memory %s %s (%d MiB at 30, %d MiB at 300)" % (how, mode, few, many),
               ["grew by more than 40 MiB"] if many > few + 40 else [])
    check("toggle", "", mode, ["bad 0"], {"/big.ttf?toggle": 1})
    check("return", "", mode, ["last 400", "first 400", "bad 0"], {"/big.ttf?back0": 2, "/big.ttf?back24": 1})
    check("again", "", mode, ["first 400", "first 400", "back 400 loaded", "back 400 loaded", "bad 0"])
    check("crowd", "", mode, ["bad 0"])
    check("frame", "", mode, ["frame 400", "frame 400", "bad 0"], {"/big.ttf?frame": 1})

# The glyphs after three hundred replacements are the ones after none.
pictures = []
for count in (0, 301):
    path = os.path.join(work, "shape%d.ppm" % count)
    lines, status, _, _ = run("shape", "#%d" % count, "--async", path)
    bad = []
    if status != 0 or lines != ["width 400"]:
        bad.append("exit %d got=%r" % (status, lines))
    else:
        with open(path, "rb") as image:
            pictures.append(image.read())
    report("shape %d" % count, bad)
report("shape same", [] if len(pictures) == 2 and pictures[0] == pictures[1] else ["the pictures differ"])

server.shutdown()
server.server_close()
print("%d failed" % failed)
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-release-host-test: PASS"
	exit 0
fi
echo "browser-font-release-host-test: FAIL"
exit 1
