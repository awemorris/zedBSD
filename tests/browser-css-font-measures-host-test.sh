#!/bin/sh
# Checks on the Linux host the CSS units measured by the element's font
# (CSS Values 4 6.1.1): ex is the height of the letter x, cap the height of the
# capitals and ic the advance of an ideograph (U+6C34).
#   three web fonts: one with sxHeight and sCapHeight in its OS/2 table, one
#     without them (the height of its x and H), one without the table's values
#     and without x, H and the ideograph (half an em, the ascent and the next
#     font's ideograph);
#   calc(), min(), zoom, font-size (measured in the parent's font) and a
#     registered <length> custom property;
#   a web font held back for 0.6 s: the lengths are those of the fallback font
#     first and of the late font's after it arrives;
#   the root's font-size (there is no parent: a ratio of the initial size), the
#     unit names in any case, and many elements styled on several threads with
#     no lane writing the engine it shares.
# Last line: browser-css-font-measures-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-font-measures-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-font-measures}
python=${PYTHON:-/usr/bin/python3}
name=browser-css-font-measures-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, re, subprocess, sys, threading, time
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

work, browser = sys.argv[1], sys.argv[2]

# A glyph that is a box of a height, on the baseline.
def box(height):
    pen = TTGlyphPen(None)
    pen.moveTo((20, 0))
    pen.lineTo((20, height))
    pen.lineTo((300, height))
    pen.lineTo((300, 0))
    pen.closePath()
    return pen.glyph()

# A font of 1000 units an em, ascent 800: its OS/2 sxHeight and sCapHeight, and whether it has x, H and the ideograph.
def font(path, x_height, cap_height, letters):
    order = [".notdef", "space", "a", "zero"]
    cmap = {32: "space", 97: "a", 48: "zero"}
    glyphs = {".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "a": box(700), "zero": box(700)}
    metrics = {".notdef": (500, 0), "space": (300, 0), "a": (400, 20), "zero": (400, 20)}
    if letters:
        order += ["x", "H", "water"]
        cmap.update({0x78: "x", 0x48: "H", 0x6c34: "water"})
        glyphs.update({"x": box(440), "H": box(730), "water": box(700)})
        metrics.update({"x": (500, 20), "H": (600, 20), "water": (1100, 20)})
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap(cmap)
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics(metrics)
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": path, "styleName": "Regular"})
    builder.setupOS2(version=4, sxHeight=x_height, sCapHeight=cap_height)
    builder.setupPost()
    builder.font.save(os.path.join(work, path))

font("full.ttf", 480, 690, True)
font("glyph.ttf", 0, 0, True)
font("bare.ttf", 0, 0, False)
font("held.ttf", 480, 690, True)

# The checks a page makes, told with console.log.  A length may differ by 0.3px (a calc() by 0.6px).
CHECK = """
function check(label, got, want, slack) {
	if (typeof got === 'number' && Math.abs(got - want) <= (slack || 0.3))
		console.log('PASS ' + label);
	else if (got === want)
		console.log('PASS ' + label);
	else
		console.log('FAIL ' + label + ': expected ' + want + ', got ' + got);
}
function width(id) { return document.getElementById(id).getBoundingClientRect().width; }
function value(id, name) { return parseFloat(getComputedStyle(document.getElementById(id))[name]); }
"""

def write(name, text):
    with open(os.path.join(work, name), "w") as out:
        out.write(text)

def page(name, style, body, script):
    write(name, '<!DOCTYPE html><meta charset="utf-8"><title>measures</title><style>body{margin:0}%s</style>'
          '<body>%s<script>%s%s</script></body>' % (style, body, CHECK, script))

FACES = ("@font-face{font-family:Full;src:url(full.ttf)}@font-face{font-family:Glyph;src:url(glyph.ttf)}"
         "@font-face{font-family:Bare;src:url(bare.ttf)}")

# The three fonts at 100px, and what is made of the units in the full one.
one = "".join('<div style="font-size:100px;font-family:%s"><span>0</span>'
              '<div id="%s-ex" style="width:1ex"></div><div id="%s-cap" style="width:1cap"></div>'
              '<div id="%s-ic" style="width:1ic"></div></div>' % (family, key, key, key)
              for family, key in (("Full", "full"), ("Glyph", "glyph"), ("Bare", "bare")))
two = ('<div style="font-size:100px;font-family:Full"><span>0</span>'
       '<div id="ch" style="width:1ch"></div>'
       '<div id="calc" style="width:calc(1ex + 1cap + 1ic + 1ch)"></div>'
       '<div id="min" style="width:min(1cap, 1ic)"></div>'
       '<div id="zoom" style="zoom:2;width:1cap"></div>'
       '<div id="fex" style="font-family:Bare;font-size:1ex"></div>'
       '<div id="fcap" style="font-family:Bare;font-size:1cap"></div>'
       '<div id="fic" style="font-family:Bare;font-size:1ic"></div>'
       '<div id="reg" style="--c:1cap"></div>'
       '<div id="upper" style="width:1IC"></div></div>')
page("fonts.html", FACES + "@property --c { syntax: '<length>'; inherits: false; initial-value: 0px }", one + two, """
setTimeout(function () {
	check('full ex', width('full-ex'), 48);
	check('full cap', width('full-cap'), 69);
	check('full ic', width('full-ic'), 110);
	check('glyph ex', width('glyph-ex'), 44);
	check('glyph cap', width('glyph-cap'), 73);
	check('glyph ic', width('glyph-ic'), 110);
	check('bare ex', width('bare-ex'), 50);
	check('bare cap', width('bare-cap'), 80);
	check('bare ic', width('bare-ic'), 100);
	check('full ch', width('ch'), 40);
	check('calc', width('calc'), 267, 0.6);
	check('min', width('min'), 69);
	check('zoom computed', value('zoom', 'width'), 69);
	check('zoom used', width('zoom'), 138);
	check('font-size ex', value('fex', 'fontSize'), 48);
	check('font-size cap', value('fcap', 'fontSize'), 69);
	check('font-size ic', value('fic', 'fontSize'), 110);
	check('registered property', getComputedStyle(document.getElementById('reg')).getPropertyValue('--c'), '69px');
	check('upper case IC', width('upper'), 110);
	check('supports ic', CSS.supports('width', '1ic'), true);
	var root = document.documentElement, size = function (given) {
		root.style.fontSize = given;
		return parseFloat(getComputedStyle(root).fontSize);
	};
	check('root ex', size('1ex'), 8);
	check('root cap', size('1cap'), 10.56);
	check('root ic', size('1ic'), 16);
	console.log('DONE');
}, 1000);
""")

# A web font held back for 0.6 s: the fallback (Glyph) first, then the late one.
ADD = "var s = document.createElement('style'); s.textContent = '@font-face{font-family:F;src:url(held.ttf)}'; document.head.appendChild(s);"
page("late.html", "@font-face{font-family:G;src:url(glyph.ttf)}#t{font-size:100px;font-family:F,G}",
     '<div id="t"><span>0</span><div id="e" style="width:1cap"></div><div id="x" style="width:1ex"></div></div>', """
setTimeout(function () {
	check('fallback cap', width('e'), 73);
	check('fallback ex', width('x'), 44);
	%s
	check('while held cap', width('e'), 73);
	setTimeout(function () {
		check('arrived cap', width('e'), 69);
		check('arrived ex', width('x'), 48);
		console.log('DONE');
	}, 1500);
}, 1000);
""" % ADD)

# Many elements styled by lanes, which leave the measuring to the walk that keeps the styles.
page("many.html", FACES + ".f{font-size:100px;font-family:Full}.w{width:1cap}",
     "<span style='font-family:Full'>0</span>" + '<div class="f">%s</div>' % ('<div class="w"></div>' * 100), """
setTimeout(function () {
	var bad = 0, boxes = document.querySelectorAll('.w');
	for (var box of boxes) {
		if (Math.abs(box.getBoundingClientRect().width - 69) > 0.3)
			bad++;
	}
	check('elements measured', boxes.length, 100);
	check('elements not one cap wide', bad, 0);
	console.log('DONE');
}, 1000);
""")

class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        if self.path == "/held.ttf":
            time.sleep(0.6)
        super().do_GET()

class QuietServer(http.server.ThreadingHTTPServer):
    def handle_error(self, request, client_address):
        pass

server = QuietServer(("127.0.0.1", 0), functools.partial(Quiet, directory=work))
threading.Thread(target=server.serve_forever, daemon=True).start()

failed = 0

# Runs a page and reports its checks.
def run(label, name, mode, want, extra=None):
    global failed
    url = "http://127.0.0.1:%d/%s" % (server.server_address[1], name)
    environment = dict(os.environ)
    if extra:
        environment.update(extra)
    args = [browser, "--run", mode, "--width=1000", "--height=800", url]
    result = subprocess.run(args, cwd=work, capture_output=True, text=True, errors="replace", timeout=120, env=environment)
    output = result.stdout + result.stderr
    with open(os.path.join(work, label.replace(" ", "-") + ".out"), "w") as out:
        out.write(output)
    bad = [line for line in output.splitlines() if line.startswith("FAIL ")]
    passed = sum(1 for line in output.splitlines() if line.startswith("PASS "))
    if result.returncode != 0:
        bad.append("the browser exits %d" % result.returncode)
    if "DONE" not in output:
        bad.append("the page did not finish")
    if passed + len([line for line in bad if line.startswith("FAIL ")]) != want:
        bad.append("%d checks ran, expected %d" % (passed, want))
    bad += [line for line in output.splitlines() if "css-lane:" in line]
    print("%s %s" % ("FAIL" if bad else "ok  ", label))
    for line in bad:
        print("     %s" % line)
    failed += 1 if bad else 0

run("three fonts", "fonts.html", "--async", 23)
for mode in ("--async", "--threads"):
    run("late font %s" % mode, "late.html", mode, 5)
run("many elements on several threads", "many.html", "--threads", 2,
    extra={"BROWSER_LAYOUT_PARALLEL": "on", "BROWSER_LAYOUT_THREADS": "4", "BROWSER_LAYOUT_GRAIN": "0",
           "BROWSER_LAYOUT_STYLE_GRAIN": "0", "BROWSER_LAYOUT_STYLE_AHEAD": "parallel"})

server.shutdown()
server.server_close()
print("%d failed" % failed)
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
