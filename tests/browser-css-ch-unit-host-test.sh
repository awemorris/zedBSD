#!/bin/sh
# Checks on the Linux host the CSS ch unit: it is the advance of the digit 0 of the font the text is drawn with
# (CSS Values 4 6.1.1), so a length of n ch is as wide as n zeros set in the same font.
#   default fonts: monospace, sans-serif, bold declared after the width, calc(), min(), ::before, letter-spacing,
#     zoom, a registered <length> custom property and font-size (measured in the parent's font);
#   a column of 80 ch takes exactly 80 characters of a monospace font on one line;
#   many elements styled on several threads (--run --threads with the styles computed in parallel): every width is
#     right and no lane writes the engine it shares;
#   a web font held back for 0.6 s: the lengths are those of the fallback font's 0 first and of the late font's after
#     it arrives (the element, its ::before and an inherited text-indent), with --run --async and --run --threads;
#   a web font without a 0 leaves the ch to the 0 of the fallback font (not half an em);
#   the same inside a srcdoc frame, also when nothing reads its boxes until the late font is due (its painting alone
#     asks for the font), and when what is above its scroll goes with the change, so that it is laid out twice;
#   the late font once more with the layout verified against a whole one (BROWSER_LAYOUT_CACHE=verify and
#     BROWSER_LAYOUT_PARALLEL=verify), with no difference and no write to the engine a lane shares.
# Last line: browser-css-ch-unit-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-ch-unit-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-ch-unit}
python=${PYTHON:-/usr/bin/python3}
name=browser-css-ch-unit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import functools, http.server, os, re, subprocess, sys, threading, time
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

work, browser = sys.argv[1], sys.argv[2]

def font(path, zero, letter):
    pen = TTGlyphPen(None)
    pen.moveTo((20, 0))
    pen.lineTo((20, 700))
    pen.lineTo((300, 700))
    pen.lineTo((300, 0))
    pen.closePath()
    order = [".notdef", "space", "a"]
    cmap = {32: "space", 97: "a"}
    metrics = {".notdef": (500, 0), "space": (300, 0), "a": (letter, 20)}
    glyphs = {".notdef": TTGlyphPen(None).glyph(), "space": TTGlyphPen(None).glyph(), "a": pen.glyph()}
    if zero is not None:
        order.append("zero")
        cmap[48] = "zero"
        metrics["zero"] = (zero, 20)
        other = TTGlyphPen(None)
        other.moveTo((20, 0))
        other.lineTo((20, 700))
        other.lineTo((300, 700))
        other.closePath()
        glyphs["zero"] = other.glyph()
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap(cmap)
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics(metrics)
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Ch", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    builder.font.save(os.path.join(work, path))

# The fallback's 0 is 400 units wide, the late font's 950 and the font without a 0 has none.
font("base.ttf", 400, 400)
font("held.ttf", 950, 950)
font("nozero.ttf", None, 950)

# The checks a page makes, told with console.log.
CHECK = """
function check(label, got, want) {
	if (Math.abs(got - want) <= 0.02)
		console.log('PASS ' + label);
	else
		console.log('FAIL ' + label + ': expected ' + want + ', got ' + got);
}
function width(id) { return document.getElementById(id).getBoundingClientRect().width; }
function value(id, name, pseudo) { return parseFloat(getComputedStyle(document.getElementById(id), pseudo || null)[name]); }
"""

def write(name, text):
    with open(os.path.join(work, name), "w") as out:
        out.write(text)

def page(name, style, body, script):
    write(name, '<!DOCTYPE html><meta charset="utf-8"><title>ch</title><style>body{margin:0}span{white-space:nowrap}%s</style>'
          '<body>%s<script>%s%s</script></body>' % (style, body, CHECK, script))

# The default fonts.  Each case sets ten (or two) zeros in the font of the element the ch measures.
ZEROS = "0000000000"
page("plain.html",
     "div{font-size:16px}"
     "@property --w { syntax: '<length>'; inherits: false; initial-value: 0px }"
     ".mono{font-family:monospace}.sans{font-family:sans-serif}.bold{font-weight:700}"
     "#m,#s{width:10ch}#b{width:10ch;font-weight:700}"
     "#c{width:calc(10ch + 4px)}#n{width:min(20ch, 100%)}"
     "#p::before{content:'';display:block;width:10ch}#p{display:inline-block}"
     "#l{letter-spacing:1ch}#z{zoom:2;width:max-content}#z1{width:10ch;font-family:monospace}"
     "#r{--w:10ch;width:var(--w)}#f{font-size:100px;font-family:monospace}#g{font-size:2ch}",
     '<div class="mono"><span id="zm">%s</span><div id="m"></div></div>'
     '<div class="sans"><span id="zs">%s</span><div id="s"></div></div>'
     '<div class="sans bold"><span id="zb">%s</span></div><div class="sans"><div id="b"></div></div>'
     '<div class="mono"><div id="c"></div><div id="n"></div><div id="p"></div><span id="l">%s</span></div>'
     '<div id="z"><div class="mono"><span id="zz">%s</span></div><div id="z1"></div></div>'
     '<div class="mono"><div id="r"></div></div>'
     '<div id="f"><span id="zf">%s</span><div id="g"></div></div>' % (ZEROS, ZEROS, ZEROS, ZEROS, ZEROS, ZEROS),
     """
var mono = width('zm'), sans = width('zs'), bold = width('zb');
check('monospace', width('m'), mono);
check('sans-serif', width('s'), sans);
check('bold after the width', width('b'), bold);
check('calc', width('c'), mono + 4);
check('min', width('n'), 2 * mono);
check('before', width('p'), mono);
check('before computed', value('p', 'width', '::before'), mono);
check('letter-spacing', value('l', 'letterSpacing'), mono / 10);
check('zoom', width('z1'), width('zz'));
check('registered property', width('r'), mono);
check('registered property value', parseFloat(getComputedStyle(document.getElementById('r')).getPropertyValue('--w')), mono);
check('font-size', value('g', 'fontSize'), 2 * width('zf') / 10);
console.log('DONE');
""")

# A column of 80 ch of a monospace font takes 80 characters, and the 81st wraps.
page("column.html",
     "div{font-family:monospace;font-size:16px;width:80ch;word-break:break-all}",
     '<div><span id="a" style="white-space:normal">%s</span></div><div><span id="b" style="white-space:normal">%s</span></div>'
     % ("a" * 80, "a" * 81),
     """
check('80 characters on one line', document.getElementById('a').getClientRects().length, 1);
check('the 81st wraps', document.getElementById('b').getClientRects().length, 2);
console.log('DONE');
""")

# Many elements of a few fonts and sizes, which the lanes of the parallel styles meet before the engine has measured.
RULES_MANY = "span{white-space:nowrap}.w{width:10ch}"
many = []
zeros_many = []
for family in range(3):
    for size in range(12, 20):
        many.append(".f%ds%d{font-family:%s;font-size:%dpx}" % (family, size, ("monospace", "sans-serif", "serif")[family], size))
        zeros_many.append('<div class="f%ds%d"><span id="z%d_%d">0000000000</span></div>' % (family, size, family, size))
boxes = ['<div class="f%ds%d"><div class="w" data-z="z%d_%d"></div></div>' % (family, size, family, size)
         for block in range(20) for family in range(3) for size in range(12, 20)]
page("many.html", RULES_MANY + "".join(many), "".join(zeros_many) + "<section>%s</section>" % "".join(boxes),
     """
var bad = 0, boxes = document.querySelectorAll('.w');
for (var box of boxes) {
	var zeros = document.getElementById(box.getAttribute('data-z')).getBoundingClientRect().width;
	if (Math.abs(box.getBoundingClientRect().width - zeros) > 0.02)
		bad++;
}
check('elements measured', boxes.length, 480);
check('elements not as wide as their zeros', bad, 0);
console.log('DONE');
""")

# The web fonts: B is the fallback the lengths start from, F arrives 0.6 s after the page names it.
FACES = "@font-face{font-family:B;src:url(base.ttf)}"
LATE = "@font-face{font-family:F;src:url(held.ttf)}"
RULES = ("#t{font-size:100px;font-family:F,B}#e{width:10ch}#b::before{content:'';display:block;width:10ch}"
         "#b{display:inline-block}#i{text-indent:2ch}")
BODY = ('<div id="t"><span id="z">0000000000</span><div id="e"></div><div id="b"></div>'
        '<div id="i"><div id="c">a</div></div></div>')
ADD = "var s = document.createElement('style'); s.textContent = '%s'; document.head.appendChild(s);" % LATE
MEASURE = """
function report(label, zeros) {
	check(label + ' zeros', width('z'), zeros);
	check(label + ' width', width('e'), zeros);
	check(label + ' before', width('b'), zeros);
	check(label + ' inherited text-indent', value('c', 'textIndent'), zeros / 5);
}
"""
page("late.html", FACES + RULES, BODY, MEASURE + """
setTimeout(function () {
	report('fallback', 400);
	%s
	report('while held', 400);
	setTimeout(function () { report('arrived', 950); console.log('DONE'); }, 1500);
}, 1000);
""" % ADD)

# A font without a 0: the fallback's 0 stands for it, and its own letters draw.
page("nozero.html", FACES + "@font-face{font-family:F;src:url(nozero.ttf)}" + RULES,
     BODY + '<div style="font-size:100px;font-family:F,B"><span id="a">aaaaaaaaaa</span></div>',
     MEASURE + """
setTimeout(function () {
	report('no zero', 400);
	check('its letters draw', width('a'), 950);
	console.log('DONE');
}, 1000);
""")

# A frame: the late font's rule goes into the frame's document, whose styles and boxes are read from the parent.
FRAME = ('<!DOCTYPE html><meta charset="utf-8"><style>%sbody{margin:0}span{white-space:nowrap}%s</style><body>%s</body>'
         % (FACES, RULES, BODY))
write("frame.html",
      '<!DOCTYPE html><meta charset="utf-8"><title>frame</title><body>'
      '<iframe id="f" style="width:990px;height:600px;border:0" srcdoc="%s"></iframe><script>%s\n'
      % (FRAME.replace('&', '&amp;').replace('"', '&quot;'), CHECK) +
      """
onload = function () {
	var d = document.getElementById('f').contentDocument, w = document.getElementById('f').contentWindow;
	function w_(id) { return d.getElementById(id).getBoundingClientRect().width; }
	function v_(id, name, pseudo) { return parseFloat(w.getComputedStyle(d.getElementById(id), pseudo || null)[name]); }
	function report(label, zeros) {
		check(label + ' zeros', w_('z'), zeros);
		check(label + ' width', w_('e'), zeros);
		check(label + ' width computed', v_('e', 'width'), zeros);
		check(label + ' before', w_('b'), zeros);
		check(label + ' inherited text-indent', v_('c', 'textIndent'), zeros / 5);
	}
	var tall = d.createElement('div');
	if (location.search == '?shorter') {
		tall.style.height = '3000px';
		d.body.appendChild(tall);
		d.scrollingElement.scrollTop = 2400;
	}
	setTimeout(function () {
		report('fallback', 400);
		var s = d.createElement('style');
		s.textContent = '%s';
		tall.remove();
		d.head.appendChild(s);
		if (location.search == '')
			report('while held', 400);
		setTimeout(function () { report('arrived', 950); console.log('DONE'); }, 1500);
	}, 1000);
};
</script></body>""" % LATE)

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

# Runs a page and reports its checks; with verify the layout is also compared with a whole one.
def run(label, name, mode, verify=False, want=0, extra=None):
    global failed
    url = "http://127.0.0.1:%d/%s" % (server.server_address[1], name)
    environment = dict(os.environ)
    if verify:
        environment["BROWSER_LAYOUT_CACHE"] = "verify"
        environment["BROWSER_LAYOUT_PARALLEL"] = "verify"
    if extra:
        environment.update(extra)
    args = [browser, "--run", "--width=1000", "--height=800", url]
    if mode:
        args.insert(2, mode)
    else:
        args.insert(2, "--settle-ms=300")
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
    if want and passed + len([line for line in bad if line.startswith("FAIL ")]) != want:
        bad.append("%d checks ran, expected %d" % (passed, want))
    if verify or extra:
        bad += [line for line in output.splitlines()
                if "shared state written" in line or re.match(r"(layout-cache|layout-parallel|frame-cache): .*(mismatch|differs) line=", line)]
    print("%s %s" % ("FAIL" if bad else "ok  ", label))
    for line in bad:
        print("     %s" % line)
    failed += 1 if bad else 0

run("default fonts", "plain.html", None, want=12)
run("80 ch column", "column.html", None, want=2)
run("many elements on several threads", "many.html", "--threads", want=2,
    extra={"BROWSER_LAYOUT_PARALLEL": "on", "BROWSER_LAYOUT_THREADS": "4", "BROWSER_LAYOUT_GRAIN": "0",
           "BROWSER_LAYOUT_STYLE_GRAIN": "0", "BROWSER_LAYOUT_STYLE_AHEAD": "parallel"})
for mode in ("--async", "--threads"):
    run("late font %s" % mode, "late.html", mode, want=12)
for mode in ("--async", "--threads"):
    run("late font in a srcdoc frame %s" % mode, "frame.html", mode, want=15)
run("late font in a frame only painted", "frame.html?painted", "--threads", want=10)
run("late font in a frame made shorter", "frame.html?shorter", "--threads", want=10)
run("font without a zero", "nozero.html", "--async", want=5)
for mode in ("--async", "--threads"):
    run("verified late font %s" % mode, "late.html", mode, verify=True, want=12)
    run("verified late font in a frame %s" % mode, "frame.html", mode, verify=True, want=15)
run("verified late font in a frame only painted", "frame.html?painted", "--threads", verify=True, want=10)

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
