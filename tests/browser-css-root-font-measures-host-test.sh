#!/bin/sh
# Checks on the Linux host the CSS units measured by the root element's font
# (rex, rcap, rch, ric) and the font units of an @container condition, which
# are measured by the container's font (CSS Values 4 6.1.1, CSS Containment 3).
#   two web fonts: one with sxHeight and sCapHeight in its OS/2 table and one
#     without them (the height of its x and H);
#   any element, calc(), a font size, zoom, registered <length> custom
#     properties and anchor-size();
#   the root's font-size and font-family changed, a root web font held back for
#     0.6 s, and the root's own font-size (there is no root font yet: a ratio);
#   @container true and false on either side of each unit, and after the
#     container's font-family changes; @media and matchMedia() read ric;
#   many elements styled on several threads with no lane writing the engine.
# Last line: browser-css-root-font-measures-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-root-font-measures-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-root-font-measures}
python=${PYTHON:-/usr/bin/python3}
name=browser-css-root-font-measures-host-test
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
    write(name, '<!DOCTYPE html><meta charset="utf-8"><title>root measures</title><style>body{margin:0}%s</style>'
          '<body>%s<script>%s%s</script></body>' % (style, body, CHECK, script))

FACES = ("@font-face{font-family:full;src:url(full.ttf)}@font-face{font-family:glyph;src:url(glyph.ttf)}")

# Every element takes the root's units from the root's font (full at 20px), whatever its own.
def four(prefix):
    return "".join('<div id="%s-%s" style="width:1%s"></div>' % (prefix, unit, unit) for unit in ("rex", "rcap", "rch", "ric"))

body = ('<span>0</span>' + four("plain") + '<div style="font:100px glyph"><span>0</span>' + four("own") +
        '<div id="size" style="font-size:1rcap"></div></div>'
        '<div style="font:100px full"><span>0</span>'
        '<div id="calc" style="width:calc(1ex + 1cap + 1ic + 1rex + 1rcap + 1ric + 1rch)"></div></div>'
        '<div id="zoom" style="zoom:2;width:1rcap"></div>'
        '<div id="reg" style="--one:1ric"></div><div id="sum" style="--two:calc(1rex + 1rcap)"></div>'
        '<div style="position:relative;height:1px">'
        '<div id="anchor" style="position:absolute;height:1px;width:calc(anchor-size(--none width, 0px) + 1rcap)"></div></div>')
page("units.html", FACES + "html{font:20px full}@property --one { syntax: '<length>'; inherits: false; initial-value: 0px }"
     "@property --two { syntax: '<length>'; inherits: false; initial-value: 0px }", body, """
setTimeout(function () {
	for (var prefix of ['plain', 'own']) {
		check(prefix + ' rex', width(prefix + '-rex'), 9.6);
		check(prefix + ' rcap', width(prefix + '-rcap'), 13.8);
		check(prefix + ' rch', width(prefix + '-rch'), 8);
		check(prefix + ' ric', width(prefix + '-ric'), 22);
	}
	check('calc', width('calc'), 280.4, 0.6);
	check('font-size rcap', value('size', 'fontSize'), 13.8);
	check('zoom computed', value('zoom', 'width'), 13.8);
	check('zoom used', width('zoom'), 27.6);
	check('registered ric', getComputedStyle(document.getElementById('reg')).getPropertyValue('--one'), '22px');
	check('registered calc', parseFloat(getComputedStyle(document.getElementById('sum')).getPropertyValue('--two')), 23.4);
	check('anchor-size fallback plus rcap', width('anchor'), 13.8);
	console.log('DONE');
}, 1000);
""")

# The root's font changes: elements with a font of their own are measured anew.
page("change.html", FACES + "html{font-size:20px;font-family:full}",
     '<span>0</span><div style="font:100px glyph"><span>0</span>' + four("a") +
     '<div style="font:30px full">' + four("b") + '</div></div>', """
function four(label, rex, rcap, rch, ric) {
	for (var prefix of ['a', 'b']) {
		check(label + ' ' + prefix + ' rex', width(prefix + '-rex'), rex);
		check(label + ' ' + prefix + ' rcap', width(prefix + '-rcap'), rcap);
		check(label + ' ' + prefix + ' rch', width(prefix + '-rch'), rch);
		check(label + ' ' + prefix + ' ric', width(prefix + '-ric'), ric);
	}
}
setTimeout(function () {
	var root = document.documentElement, size = function (given) {
		root.style.fontSize = given;
		return parseFloat(getComputedStyle(root).fontSize);
	};
	four('start', 9.6, 13.8, 8, 22);
	root.style.fontSize = '40px';
	four('40px', 19.2, 27.6, 16, 44);
	root.style.fontSize = '20px';
	root.style.fontFamily = 'glyph';
	four('glyph', 8.8, 14.6, 8, 22);
	root.style.fontFamily = 'full';
	four('full again', 9.6, 13.8, 8, 22);
	check('root rex', size('2rex'), 16);
	check('root rcap', size('2rcap'), 21.12);
	check('root rch', size('2rch'), 16);
	check('root ric', size('2ric'), 32);
	console.log('DONE');
}, 1000);
""")

# A root web font held back for 0.6 s: the fallback (glyph) first, then the late one.
ADD = "var s = document.createElement('style'); s.textContent = '@font-face{font-family:F;src:url(held.ttf)}'; document.head.appendChild(s);"
page("late.html", "@font-face{font-family:G;src:url(glyph.ttf)}html{font-size:20px;font-family:F,G}",
     '<span>0</span><div style="font:100px G"><span>0</span>'
     '<div id="e" style="width:1rcap"></div><div id="x" style="width:1rex"></div></div>', """
setTimeout(function () {
	check('fallback rcap', width('e'), 14.6);
	check('fallback rex', width('x'), 8.8);
	%s
	check('while held rcap', width('e'), 14.6);
	setTimeout(function () {
		check('arrived rcap', width('e'), 13.8);
		check('arrived rex', width('x'), 9.6);
		console.log('DONE');
	}, 1500);
}, 1000);
""" % ADD)

# Each unit of an @container condition, one true and one false: the container is 500px wide, its font full at 10px.
# rex, rcap, rch and ric are the root's (full at 20px); @media takes ric as the initial em (16px).
PAIRS = (("ex", 104, 105), ("cap", 72, 73), ("ch", 125, 126), ("ic", 45, 46),
         ("rex", 52, 53), ("rcap", 36, 37), ("rch", 62, 63), ("ric", 22, 23))
GREEN = "color:rgb(0, 128, 0)"
rules = "".join("@container (min-width: %d%s){#%s-t{%s}}@container (min-width: %d%s){#%s-f{%s}}"
                % (yes, unit, unit, GREEN, no, unit, unit, GREEN) for unit, yes, no in PAIRS)
rules += ("@container (min-width: 68cap){#keep{%s}}@container (min-width: 69cap){#flip{%s}}"
          "@media (min-width: 62ric){#media-t{%s}}@media (min-width: 63ric){#media-f{%s}}") % (GREEN, GREEN, GREEN, GREEN)
ids = [unit + suffix for unit, _, _ in PAIRS for suffix in ("-t", "-f")] + ["keep", "flip"]
page("container.html", FACES + "html{font:20px full}.q{font:100px glyph}" + rules,
     '<span>0</span><div id="c" style="font:10px full;container-type:inline-size;width:500px"><span>0</span>' +
     "".join('<div class="q" id="%s">0</div>' % name for name in ids) +
     '</div><div id="media-t"></div><div id="media-f"></div>', """
function green(id) { return getComputedStyle(document.getElementById(id)).color === 'rgb(0, 128, 0)'; }
setTimeout(function () {
	for (var unit of ['ex', 'cap', 'ch', 'ic', 'rex', 'rcap', 'rch', 'ric']) {
		check(unit + ' true', green(unit + '-t'), true);
		check(unit + ' false', green(unit + '-f'), false);
	}
	check('68cap in full', green('keep'), true);
	check('69cap in full', green('flip'), true);
	check('media 62ric', green('media-t'), true);
	check('media 63ric', green('media-f'), false);
	check('matchMedia 1ric', matchMedia('(min-width:1ric)').matches, true);
	check('matchMedia 63ric', matchMedia('(min-width:63ric)').matches, false);
	document.getElementById('c').style.fontFamily = 'glyph';
	setTimeout(function () {
		check('68cap in glyph', green('keep'), true);
		check('69cap in glyph', green('flip'), false);
		check('cap in glyph', green('cap-t'), false);
		console.log('DONE');
	}, 500);
}, 1000);
""")

# Many elements styled by lanes, which leave the measuring to the walk that keeps the styles.
page("many.html", FACES + "html{font:20px full}.g{font:100px glyph}.w{width:1rcap}",
     '<span>0</span><div class="g"><span>0</span>%s</div>' % ('<div class="w"></div>' * 100), """
setTimeout(function () {
	var bad = 0, boxes = document.querySelectorAll('.w');
	for (var box of boxes) {
		if (Math.abs(box.getBoundingClientRect().width - 13.8) > 0.3)
			bad++;
	}
	check('elements measured', boxes.length, 100);
	check('elements not one rcap wide', bad, 0);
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

run("units of the root's font", "units.html", "--async", 15)
run("the root's font changes", "change.html", "--async", 36)
for mode in ("--async", "--threads"):
    run("late root font %s" % mode, "late.html", mode, 5)
run("container conditions", "container.html", "--async", 25)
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
