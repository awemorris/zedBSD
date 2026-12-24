#!/bin/sh
# Checks on the Linux host that text takes a web font a script brings in after the page came to rest: one second
# after the load the script adds an @font-face rule (a style element, insertRule, an adopted sheet, a link), adds a
# FontFace to document.fonts, or names a family the page declares but never used (font-family, a class).  Each is
# tried with a font the server gives at once, with one it holds back for 0.6 s, and with a first source that fails.
# Some are also read in document.fonts.ready.then right after the change (a font that is not there settles it too),
# on pages that read document.fonts.ready while they load and on pages that first ask for it then; with no change of
# fonts the ready promise stays the same one.  A frame's document is given the rule by its parent, and its own
# document.fonts.ready read (--run --threads).
# The boxes of base.ttf are 400 units wide and those of the late font 950, so that a text's width names its font:
#   --run --async: the width a timer of the page reads 1.5 s later (the headless clock waits for the font),
#   --run --threads: the same with the page on its own threads, as the window runs it (two of the ways),
#   --render --async: the ink of the picture (the glyphs drawn are the ones measured).
# Last line: browser-font-late-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-late-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-late}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-late-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, re, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

work, browser = sys.argv[1], sys.argv[2]

def font(path, advance):
    pen = TTGlyphPen(None)
    pen.moveTo((20, 0))
    pen.lineTo((20, 700))
    pen.lineTo((advance - 20, 700))
    pen.lineTo((advance - 20, 0))
    pen.closePath()
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "space", "a"])
    builder.setupCharacterMap({32: "space", 97: "a"})
    builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "a": pen.glyph()})
    builder.setupHorizontalMetrics({".notdef": (500, 0), "space": (300, 0), "a": (advance, 20)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Late", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.font.save(os.path.join(work, path))

font("base.ttf", 400)
font("now.ttf", 950)
font("held.ttf", 950)

# Each way: the page's own rules (RULE is the late font's @font-face) and what the script does.
WAYS = {
    "style": ("#t{font-family:F,B}",
              "var s = document.createElement('style'); s.textContent = 'RULE'; document.head.appendChild(s);"),
    "insertRule": ("#t{font-family:F,B}", "document.styleSheets[0].insertRule('RULE', 0);"),
    "adopted": ("#t{font-family:F,B}",
                "var s = new CSSStyleSheet(); s.replaceSync('RULE'); document.adoptedStyleSheets = [s];"),
    "link": ("#t{font-family:F,B}",
             "var l = document.createElement('link'); l.rel = 'stylesheet'; l.href = 'SHEET'; document.head.appendChild(l);"),
    "FontFace": ("#t{font-family:F,B}", "document.fonts.add(new FontFace('F', 'SOURCES'));"),
    "font-family": ("RULE#t{font-family:B}", "t.style.fontFamily = 'F,B';"),
    "class": ("RULE#t{font-family:B}#t.on{font-family:F,B}", "t.className = 'on';"),
}
SOURCES = {"now": "url(now.ttf)", "held": "url(held.ttf)", "second": "url(none.ttf),url(now.ttf)"}

# What the page does after its change: reads the width 1.5 s later.
LATER = 'setTimeout(function () { console.log("RES " + before + " " + w()); }, 1500);'
# Or reads it when document.fonts.ready, asked at once, settles.
READY = ('var p = document.fonts.ready; console.log("NOW " + document.fonts.status);\n'
         'p.then(function () { console.log("RDY " + before + " " + w() + " " + document.fonts.status); });')

def page(way, source, after=LATER, suffix="", first=""):
    rule = "@font-face{font-family:F;src:%s}" % SOURCES[source]
    sheet = source + ".css"
    with open(os.path.join(work, sheet), "w") as out:
        out.write(rule)
    css, script = (part.replace("RULE", rule).replace("SHEET", sheet).replace("SOURCES", SOURCES[source]) for part in WAYS[way])
    name = "%s-%s%s.html" % (way, source, suffix)
    with open(os.path.join(work, name), "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><title>late</title><style>@font-face{font-family:B;src:url(base.ttf)}'
                  '#t{font-size:100px;white-space:nowrap}%s</style><style>body{margin:0;background:#fff;color:#000}</style>'
                  '<body><div><span id="t">aaaaaaaaaa</span></div><script>var t = document.getElementById("t"), before;%s\n'
                  'function w() { return t.getBoundingClientRect().width.toFixed(0); }\n'
                  'onload = function () { setTimeout(function () { before = w(); %s\n'
                  '%s }, 1000); };</script></body>' % (css, first, script, after))
    return name

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == "/held.ttf":
            time.sleep(0.6)
        super().do_GET()

# The browser may close a connection while a font is still sent.  That is not a failure, and a thread that reported it
# on stderr while this process ends would abort the process.
class QuietServer(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

server = QuietServer(("127.0.0.1", 0), functools.partial(Quiet, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()

def run(name, *args):
    url = "http://127.0.0.1:%d/%s" % (server.server_address[1], name)
    result = subprocess.run([browser] + list(args) + ["--width=1000", "--height=200", url],
                            cwd=work, capture_output=True, text=True, errors="replace", timeout=120)
    if result.returncode != 0:
        return "the browser exits %d: %s" % (result.returncode, result.stderr[-500:])
    return result.stdout + result.stderr

# The width before and after the script's change.
def widths(name, mode):
    found = re.search(r"RES (\d+ \d+)", run(name, "--run", mode))
    if found is None or found.group(1) != "400 950":
        return ["%s widths %s" % (mode, found.group(1) if found else "none")]
    return []

# The dark pixels of a row across the ten boxes, each 91 wide.
def ink(name):
    picture = name + ".ppm"
    run(name, "--render", "--async", "--output=" + picture)
    data = open(os.path.join(work, picture), "rb").read()
    header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
    width = int(header.group(1))
    row = data[header.end() + 60 * width * 3:header.end() + 61 * width * 3]
    dark = sum(1 for index in range(0, len(row), 3) if row[index] < 128)
    if abs(dark - 910) > 10:
        return ["ink %d" % dark]
    return []

def check(case):
    way, source = case
    name = page(way, source)
    bad = widths(name, "--async") + ink(name)
    if way in ("style", "font-family"):
        bad += widths(name, "--threads")
    return "%s, %s font" % (way, source), bad

# The width document.fonts.ready gives, right after the change: the late font's (950), or the next family's when the
# late one is not there (400).  A font held back keeps the set loading until it comes.
def check_ready(case):
    way, source, early = case
    name = page(way, source, READY, "-ready" if early else "-first", "\ndocument.fonts.ready;" if early else "")
    want = "400 %d loaded" % (400 if source == "missing" else 950)
    bad = []
    for mode in ("--async", "--threads"):
        text = run(name, "--run", mode)
        found = re.search(r"RDY (\d+ \d+ \w+)", text)
        if found is None or found.group(1) != want:
            bad.append("%s ready %s" % (mode, found.group(1) if found else "none"))
        if early and source == "held" and "NOW loading" not in text:
            bad.append("%s status not loading" % mode)
    return "%s, %s font, ready%s" % (way, source, "" if early else " first asked then"), bad

# With no change of fonts (nothing changed, then only a colour) the ready promise stays the one it was.
def check_same(mode):
    name = "same.html"
    with open(os.path.join(work, name), "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><title>same</title><style>@font-face{font-family:B;src:url(base.ttf)}'
                  '#t{font-family:B}</style><body><span id="t">aaaaaaaaaa</span><script>var first = document.fonts.ready;\n'
                  'onload = function () { setTimeout(function () { var a = first === document.fonts.ready;\n'
                  'document.getElementById("t").style.color = "red";\n'
                  'console.log("SAME " + a + " " + (first === document.fonts.ready) + " " + document.fonts.status); }, 1000); };'
                  '</script></body>')
    text = run(name, "--run", mode)
    found = re.search(r"SAME (\w+ \w+ \w+)", text)
    bad = []
    if found is None or found.group(1) != "true true loaded":
        bad.append("%s same %s" % (mode, found.group(1) if found else "none"))
    return "no change of fonts, ready, %s" % mode, bad

# The same for a frame: the parent adds the late font's rule to the frame's document and reads that document's
# fonts.ready, first asked then or asked before the change.
def check_frame(case):
    source, early = case
    label = "frame-%s-%s" % (source, "ready" if early else "first")
    with open(os.path.join(work, "child.html"), "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><style>@font-face{font-family:B;src:url(base.ttf)}body{margin:0}'
                  '#t{font-size:100px;white-space:nowrap;font-family:F,B}</style><body><span id="t">aaaaaaaaaa</span></body>')
    name = label + ".html"
    with open(os.path.join(work, name), "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><title>frame</title>'
                  '<body><iframe id="f" src="child.html" style="width:990px;height:150px;border:0"></iframe><script>\n'
                  'onload = function () { var d = document.getElementById("f").contentDocument;%s\n'
                  'function w() { return d.getElementById("t").getBoundingClientRect().width.toFixed(0); }\n'
                  'setTimeout(function () { var before = w(), s = d.createElement("style");\n'
                  's.textContent = "@font-face{font-family:F;src:%s}"; d.head.appendChild(s);\n'
                  'd.fonts.ready.then(function () { console.log("RDY " + before + " " + w() + " " + d.fonts.status); });\n'
                  '}, 1000); };</script></body>' % (" d.fonts.ready;" if early else "", SOURCES[source]))
    want = "400 %d loaded" % (400 if source == "missing" else 950)
    found = re.search(r"RDY (\d+ \d+ \w+)", run(name, "--run", "--threads"))
    bad = []
    if found is None or found.group(1) != want:
        bad.append("--threads ready %s" % (found.group(1) if found else "none"))
    return "frame, %s font, ready%s" % (source, "" if early else " first asked then"), bad

cases = [(way, source) for way in WAYS for source in SOURCES]
SOURCES["missing"] = "url(none.ttf)"
ready_cases = [(way, source, early) for way in ("style", "font-family", "class", "FontFace") for source in ("now", "held", "missing")
               for early in (True, False)]
failed = 0
total = 0
with ThreadPoolExecutor(3) as pool:
    results = list(pool.map(check, cases)) + list(pool.map(check_ready, ready_cases))
    results += list(pool.map(check_frame, [("held", False), ("held", True), ("missing", True)]))
    results += list(pool.map(check_same, ("--async", "--threads")))
    for name, bad in results:
        print("%s %s %s" % ("FAIL" if bad else "ok  ", name, "; ".join(bad)))
        failed += 1 if bad else 0
        total += 1
print("%d of %d failed" % (failed, total))
server.shutdown()
server.server_close()
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-late-host-test: PASS"
	exit 0
fi
echo "browser-font-late-host-test: FAIL"
exit 1
