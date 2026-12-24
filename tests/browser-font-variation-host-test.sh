#!/bin/sh
# Checks the weight axis of variable web fonts (text/font.c, page/fonts.c) on the Linux host.  The fonts are made
# here: 'a' is a box whose advance in font units is the weight it is drawn at, so a text's width names the value its
# face was set to.  For each @font-face font-weight (a range, a narrower range, one weight, normal, none, auto) and a
# script's FontFace, and for several weights asked, the page checks
#   the width of the text (the value of the wght axis),
#   whether the text is emboldened by the browser ("bold 1" in the paint dump),
#   the ink of the rendered picture (the outlines are the instance's, drawn by the drawing's own faces),
# and that a static font declared at three weights stays one face while a variable font opens one a value.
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

def font(path, variable):
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "space", "a"])
    builder.setupCharacterMap({32: "space", 97: "a"})
    builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "a": box(20, 380)})
    builder.setupHorizontalMetrics({".notdef": (500, 0), "space": (300, 0), "a": (400, 20)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Vary", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    if variable:
        builder.setupFvar([("wght", 100, 400, 900, "Weight")], [])
        def move(by):
            # The right side of the box and the right phantom point move together: advance = weight.
            return [(0, 0), (0, 0), (by, 0), (by, 0), (0, 0), (by, 0), (0, 0), (0, 0)]
        builder.setupGvar({"a": [TupleVariation({"wght": (0.0, 1.0, 1.0)}, move(500)),
                                 TupleVariation({"wght": (-1.0, -1.0, 0.0)}, move(-300))]})
    builder.font.save(os.path.join(work, path))

font("v.ttf", True)
font("s.ttf", False)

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
class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=work))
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

sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "browser-font-variation-host-test: PASS"
	exit 0
fi
echo "browser-font-variation-host-test: FAIL"
exit 1
