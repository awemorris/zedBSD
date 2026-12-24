#!/bin/sh
# Checks the weight axis of variable web fonts (text/font.c, page/fonts.c) on the Linux host.  The fonts are made
# here: 'a' is a box whose advance in font units is the weight it is drawn at, so a text's width names the value its
# face was set to.  For each @font-face font-weight (a range, a narrower range, one weight, normal, none, auto) and a
# script's FontFace, and for several weights asked, the page checks
#   the width of the text (the value of the wght axis),
#   whether the text is emboldened by the browser ("bold 1" in the paint dump),
#   the ink of the rendered picture (the outlines are the instance's, drawn by the drawing's own faces),
# and that a static font declared at three weights stays one face while a variable font opens one a value.
# Then, on pages of their own:
#   weights are set in steps of ten, so that a script moving one by one takes 81 faces from 100 to 900,
#   past the most faces weights may open, a weight takes the nearest open one (of two as near, the lighter),
#     and a web font that arrives afterwards still opens,
#   weights outside the file's axis open no faces of their own,
#   faces of a font-weight: auto and of a given weight that share a family both draw their characters, the auto
#     one's variable font at the weight asked and the other's kept within its rule's.
# Last line: browser-font-variation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-variation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-variation}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-font-variation-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, re, subprocess, sys, threading
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib.tables.TupleVariation import TupleVariation

work, browser = sys.argv[1], sys.argv[2]

def box(x0, x1):
    pen = TTGlyphPen(None)
    pen.moveTo((x0, 0))
    pen.lineTo((x0, 700))
    pen.lineTo((x1, 700))
    pen.lineTo((x1, 0))
    pen.closePath()
    return pen.glyph()

def font(path, variable, advance=400, axis=(100, 400, 900)):
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "space", "a", "b"])
    builder.setupCharacterMap({32: "space", 97: "a", 98: "b"})
    builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(),
                       "a": box(20, advance - 20), "b": box(20, advance - 20)})
    builder.setupHorizontalMetrics({".notdef": (500, 0), "space": (300, 0), "a": (advance, 20), "b": (advance, 20)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Vary", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    if variable:
        low, normal, high = axis
        builder.setupFvar([("wght", low, normal, high, "Weight")], [])
        def move(by):
            # The right side of the box and the right phantom point move together: advance = weight.
            return [(0, 0), (0, 0), (by, 0), (by, 0), (0, 0), (by, 0), (0, 0), (0, 0)]
        builder.setupGvar({glyph: [TupleVariation({"wght": (0.0, 1.0, 1.0)}, move(high - normal)),
                                   TupleVariation({"wght": (-1.0, -1.0, 0.0)}, move(low - normal))] for glyph in "ab"})
    builder.font.save(os.path.join(work, path))

font("v.ttf", True)
font("s.ttf", False)
font("v2.ttf", True)
font("v3.ttf", True)
font("narrow.ttf", True, axis=(300, 400, 700))
font("zero.ttf", True, axis=(0, 400, 1000))
font("late.ttf", False, advance=950)
font("w750.ttf", False, advance=750)
font("w850.ttf", False, advance=850)

def clamp(value, low, high):
    return min(max(value, low), high)

# Each family: its rules, the value a weight asked for gives, and whether the browser emboldens it.
ASKED = [1, 200, 400, 450, 700, 900]
FAMILIES = [
    ("R19", ["font-weight:100 900"], lambda w: clamp(w, 100, 900), lambda w: False),
    ("R35", ["font-weight:300 500"], lambda w: clamp(w, 300, 500), lambda w: w >= 600),
    ("R400", ["font-weight:400"], lambda w: 400, lambda w: w >= 600),
    ("RN", ["font-weight:normal"], lambda w: 400, lambda w: w >= 600),
    ("RA", [""], lambda w: clamp(w, 100, 900), lambda w: False),
    ("RU", ["font-weight:700;font-weight:auto"], lambda w: clamp(w, 100, 900), lambda w: False),
    ("JS", [], lambda w: 400, lambda w: w >= 600),
]
STATIC = ["font-weight:300", "font-weight:400", "font-weight:700"]
css = ""
for name, rules, _, _ in FAMILIES:
    for rule in rules:
        css += "@font-face{font-family:%s;src:url(v.ttf);%s}" % (name, rule)
for rule in STATIC:
    css += "@font-face{font-family:S;src:url(s.ttf);%s}" % rule
rows = [(name, w) for name, _, _, _ in FAMILIES for w in ASKED] + [("S", w) for w in ASKED]
body = "".join('<div><span style="font-family:%s;font-weight:%d">aaaaaaaaaa</span></div>' % row for row in rows)
page = ('<!DOCTYPE html><meta charset="utf-8"><title>weights</title><style>%s'
        'body{margin:0;background:#fff;color:#000}div{height:120px;line-height:120px;font-size:100px;white-space:nowrap}</style>'
        '<body>%s<script>var face = new FontFace("JS", "url(v.ttf)"); document.fonts.add(face); face.load();\n'
        'onload = function () { face.loaded.then(function () { return document.fonts.ready; }).then(function () {\n'
        'setTimeout(function () { console.log("WIDTHS " + Array.prototype.map.call(document.querySelectorAll("span"),\n'
        'function (s) { return s.getBoundingClientRect().width.toFixed(2); }).join(" ")); }, 500); }); };</script></body>') % (css, body)
with open(os.path.join(work, "page.html"), "w") as out:
    out.write(page)

# The page is served over http from this process, so that the faces of one file share its bytes as a site's do.
# late.ttf is held back until a page asks for "go".
go = threading.Event()

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == "/go":
            go.set()
        if self.path == "/late.ttf":
            go.wait(30)
        super().do_GET()

# The browser may close a connection while a font is still sent.  That is not a failure, and a thread that reported it
# on stderr while this process ends would abort the process.
class QuietServer(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

server = QuietServer(("127.0.0.1", 0), functools.partial(Quiet, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()
url = "http://127.0.0.1:%d/page.html" % server.server_address[1]

WIDTH, HEIGHT = 1000, 120 * len(rows)
def run(*args):
    result = subprocess.run([browser] + list(args) + ["--async", "--width=%d" % WIDTH, "--height=%d" % HEIGHT, url],
                            cwd=work, capture_output=True, text=True, errors="replace", timeout=120)
    if result.returncode != 0:
        sys.exit("FAIL the browser exits %d: %s" % (result.returncode, result.stderr[-2000:]))
    return result.stdout + result.stderr

failed = []
def report(name, bad):
    print("%s %s %s" % ("FAIL" if bad else "ok  ", name, "; ".join(bad[:8])))
    if bad:
        failed.append(name)

# What the rules say each row is drawn as.  The static family has a face at 300, 400 and 700, so the weight asked
# picks one that needs no emboldening; its box is the one the file has.
want = []
for name, asked in rows:
    if name == "S":
        want.append((name, asked, 400, False))
    else:
        _, _, value, bold = next(f for f in FAMILIES if f[0] == name)
        want.append((name, asked, value(asked), bold(asked)))

found = re.search(r"WIDTHS ([0-9. ]+)", run("--run"))
widths = [float(v) for v in found.group(1).split()] if found else []
report("the width is the weight's", ["%s@%d %.2f != %d" % (n, a, got, v) for (n, a, v, _), got in zip(want, widths)
                                     if abs(got - v) > 0.05] + ([] if len(widths) == len(rows) else ["%d widths" % len(widths)]))

items = []
for line in run("--dump=paint").splitlines():
    found = re.match(r'\s*text (\S+) (\S+) \S+ face (\d+) bold (\d+) .*"a+"', line)
    if found:
        items.append((float(found.group(2)), int(found.group(3)), int(found.group(4))))
items.sort()
if len(items) != len(rows):
    report("the paint items", ["%d text items for %d rows" % (len(items), len(rows))])
else:
    report("the browser emboldens only a face lighter than bold",
           ["%s@%d bold %d" % (n, a, item[2]) for (n, a, _, b), item in zip(want, items) if item[2] != int(b)])
    static = sorted(set(item[1] for (n, _, _, _), item in zip(want, items) if n == "S"))
    report("a static font is one face at every weight", [] if len(static) == 1 else ["faces %r" % static])
    values = {}
    for (n, a, v, _), item in zip(want, items):
        if n == "R19":
            values[v] = item[1]
    report("a variable font opens a face a value", [] if len(set(values.values())) == len(values) else ["%r" % values])

run("--render", "--output=page.ppm")
data = open(os.path.join(work, "page.ppm"), "rb").read()
header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", data)
pixels = data[header.end():]
bad = []
for index, (name, asked, value, bold) in enumerate(want):
    start = index * 120 * WIDTH * 3
    ink = sum(255 - byte for byte in pixels[start:start + 120 * WIDTH * 3:3]) / 255.0
    # Ten boxes, (value - 40) / 10 pixels wide and 70 high.
    plain = 70.0 * (value - 40)
    if not bold and abs(ink - plain) > plain * 0.02:
        bad.append("%s@%d ink %.0f != %.0f" % (name, asked, ink, plain))
    if bold and ink < plain * 1.05:
        bad.append("%s@%d ink %.0f not emboldened past %.0f" % (name, asked, ink, plain))
report("the ink is the instance's", bad)

# The pages of their own: a text's width in pixels is the advance of its glyphs in units over ten, times their number.
def script_page(name, css, body, script):
    with open(os.path.join(work, name), "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><style>%sbody{margin:0}span{font-size:100px;white-space:nowrap}</style>'
                  '<body>%s<script>function w(id) { return document.getElementById(id).getBoundingClientRect().width.toFixed(2); }\n'
                  '%s</script></body>' % (css, body, script))

def widths_of(name):
    global url
    url = "http://127.0.0.1:%d/%s" % (server.server_address[1], name)
    found = re.search(r"RES ([0-9. ]+)", run("--run"))
    return [float(v) for v in found.group(1).split()] if found else []

def check(what, name, wanted):
    got = widths_of(name)
    good = len(got) == len(wanted) and all(abs(g - v) <= 0.5 for g, v in zip(got, wanted))
    report(what, [] if good else ["%r != %r" % (got, wanted)])

# Weights between the steps of ten take the nearest step.
script_page("steps.html", "@font-face{font-family:V;src:url(v.ttf);font-weight:100 900}",
            "".join('<div><span id="w%d" style="font-family:V;font-weight:%d">aaaaaaaaaa</span></div>' % (w, w) for w in (351, 355, 896)),
            'onload = function () { document.fonts.ready.then(function () { setTimeout(function () {'
            ' console.log("RES " + ["w351", "w355", "w896"].map(w).join(" ")); }, 500); }); };')
check("weights are set in steps of ten", "steps.html", [350, 360, 900])

# The least weight takes the first step, not none, on an axis that starts at 0.
script_page("least.html", "@font-face{font-family:Z;src:url(zero.ttf)}",
            "".join('<div><span id="w%d" style="font-family:Z;font-weight:%d">aaaaaaaaaa</span></div>' % (w, w) for w in (1, 700, 100)),
            'onload = function () { document.fonts.ready.then(function () { setTimeout(function () {'
            ' console.log("RES " + ["w1", "w700", "w100"].map(w).join(" ")); }, 500); }); };')
check("the least weight is a weight of its own", "least.html", [10, 700, 100])

# Once the variable fonts have arrived, a script steps spans through weights and asks more, then lets the late
# font come and waits for the text in it to change.
def stepped(steps, asks):
    return """function start() {
var ids = %s;
if (!ids.every(function (id) { return w(id) === "400.00"; })) { setTimeout(start, 50); return; }
function set(id, weight) { document.getElementById(id).style.fontWeight = weight; return w(id); }
%s.forEach(function (step) { for (var i = step[1]; i <= step[2]; i += step[3]) set(step[0], i); });
var asked = %s.map(function (ask) { return set(ask[0], ask[1]); }), before = w("z"), tries = 0;
fetch("go");
function wait() {
if (w("z") === before && tries++ < 100) { setTimeout(wait, 50); return; }
console.log("RES " + asked.join(" ") + " " + w("z")); }
wait(); }
setTimeout(start, 50);""" % (sorted(set(ask[0] for ask in asks)), [list(step) for step in steps], [list(ask) for ask in asks])

def spans(families):
    return "".join('<div><span id="%s" style="font-family:%s;font-weight:400">aaaaaaaaaa</span></div>' % (name, family)
                   for name, family in families + [("z", "L")])

LATE = "@font-face{font-family:L;src:url(late.ttf)}"
# 128 faces may open for weights.  b takes 40 (100 to 900 by 20) and a, moved one by one, 80 (100 to 900 by 10,
# 400 open already), which leaves 8 for c (100 to 170).  b's 130 is then as far from 120 as from 140.
css = LATE + "".join("@font-face{font-family:%s;src:url(%s);font-weight:100 900}" % pair for pair in
                     (("V", "v.ttf"), ("U", "v2.ttf"), ("T", "v3.ttf")))
script_page("limit.html", css, spans([("a", "V"), ("b", "U"), ("c", "T")]),
            stepped([("b", 100, 900, 20), ("a", 100, 900, 1), ("c", 100, 170, 10)], [("a", 900), ("b", 130), ("c", 200)]))
check("a weight moved one by one takes a face a step, past the faces the nearest one, and a later font opens",
      "limit.html", [900, 120, 170, 950])
go.clear()
script_page("clamp.html", LATE + "@font-face{font-family:C;src:url(narrow.ttf);font-weight:1 1000}", spans([("a", "C")]),
            stepped([("a", 1, 299, 1)], [("a", 500)]))
check("weights outside the axis open no faces", "clamp.html", [500, 950])

# Faces of auto and of a given weight in one family: the characters of both are the family's.
def pair(family, first, first_rule, second, second_rule):
    return ("@font-face{font-family:%s;src:url(%s);unicode-range:U+61;%s}"
            "@font-face{font-family:%s;src:url(%s);unicode-range:U+62;%s}") % (family, first, first_rule, family, second, second_rule)

css = (pair("M", "w750.ttf", "font-weight:normal", "w850.ttf", "")
       + pair("N", "v.ttf", "", "w850.ttf", "font-weight:normal")
       + pair("O", "v.ttf", "font-weight:normal", "w850.ttf", ""))
body = "".join('<div><span id="%s%s" style="font-family:%s;font-weight:%d">%s</span></div>' % (family, letter, family, weight, letter)
               for family, weight in (("M", 400), ("N", 500), ("O", 500)) for letter in "ab")
script_page("mixed.html", css, body,
            'onload = function () { setTimeout(function () { console.log("RES " + ["Ma", "Mb", "Na", "Nb", "Oa", "Ob"].map(w).join(" ")); }, 1500); };')
check("auto and a given weight in one family both draw", "mixed.html", [75, 85, 50, 85, 40, 85])

go.set()
server.shutdown()
server.server_close()
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-variation-host-test: PASS"
	exit 0
fi
echo "browser-font-variation-host-test: FAIL"
exit 1
