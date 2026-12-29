#!/bin/sh
# Checks the painting of ::highlight() ranges' backgrounds (CSS Custom
# Highlight API): the ranges' order and priority, the styles inherited from
# the elements above, ligatures' parts, fragments of several boxes
# and lines, justified, right-to-left and vertical text, iframes' own
# registries, what paints nothing, and the time of many ranges.
# Last line: browser-highlight-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-highlight-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-highlight-paint}
name=browser-highlight-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" "$name" <<'PY'
import html, os, subprocess, sys

browser, work, test_name = sys.argv[1:4]
W = 640
failed = 0

WHITE = (255, 255, 255)
YELLOW = (255, 255, 0)
BLUE = (0, 0, 255)
RED = (255, 0, 0)
HALF_BLUE = (127, 127, 255)

STYLE = ('html,body{margin:0;padding:0;background:#fff;color:#000}'
         'p{margin:0;font:40px/60px monospace}'
         'i{font-style:normal}'
         '.y{background:#ff0}.b{background:#00f}.hb{background:rgba(0,0,255,.5)}'
         '::highlight(a){background-color:#ff0}::highlight(b){background-color:#00f}'
         '::highlight(h){background-color:rgba(0,0,255,.5)}')

# The script's helpers: a text's node, a range, and a highlight registered by name.
SCRIPT = ('function t(id){return document.getElementById(id).firstChild}'
          'function R(a,i,b,j){var r=new Range();r.setStart(a,i);r.setEnd(b,j);return r}'
          'function S(a,i,b,j){return new StaticRange({startContainer:a,startOffset:i,endContainer:b,endOffset:j})}'
          'function H(n){var h=new Highlight();for(var k=1;k<arguments.length;k++)h.add(arguments[k]);'
          'CSS.highlights.set(n,h);return h}')

def write(case, body, script="", style=""):
    path = os.path.join(work, case + ".html")
    with open(path, "w") as f:
        f.write('<!DOCTYPE html><meta charset="utf-8"><style>' + STYLE + style + '</style>' + body)
        if script:
            f.write('<script>' + SCRIPT + script + '</script>')
    return path

def render(case, body, script="", style="", height=200):
    path = write(case, body, script, style)
    ppm = os.path.join(work, case + ".ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    subprocess.run([browser, "--render", "--settle-ms=300", "--output=" + ppm,
                    "--width=%d" % W, "--height=%d" % height, path],
                   cwd=work, capture_output=True, timeout=60)
    with open(ppm, "rb") as f:
        data = f.read().split(b"\n", 3)[3]
    return data

def pixel(data, x, y):
    at = (int(y) * W + int(x)) * 3
    return tuple(data[at:at + 3])

def near(a, b):
    return all(abs(x - y) <= 8 for x, y in zip(a, b))

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s: %s" % (label, detail))
        failed = 1

def same(label, data, reference):
    worst = max(abs(a - b) for a, b in zip(data, reference))
    check(label, worst <= 8 and len(data) == len(reference), "differs from the reference by %d" % worst)

def at(label, data, points):
    wrong = ["(%d,%d) %r != %r" % (x, y, pixel(data, x, y), color)
             for x, y, color in points if not near(pixel(data, x, y), color)]
    check(label, not wrong, "; ".join(wrong[:4]))

def probe():
    # The advance of a character, the top of the first line's text, and the place of each character of a right-to-left line.
    path = write("probe", '<p id="t">XXXXXXXXXX</p>', "function r(n,i){var b=R(n,i,n,i+1).getClientRects()[0];"
                 "console.log('R',b.left,b.top,b.width,b.height)}r(t('t'),0);r(t('t'),1);"
                 "document.body.innerHTML='<p id=r dir=rtl style=width:400px>\u05d0\u05d1\u05d2\u05d3\u05d4 XYZ</p>';"
                 "for(var i=0;i<9;i++)r(t('r'),i)")
    out = subprocess.run([browser, "--run", "--settle-ms=300", "--width=%d" % W, "--height=200", path],
                         cwd=work, capture_output=True, timeout=60).stdout.decode("utf-8", "replace")
    rects = [[float(v) for v in line.split()[1:5]] for line in out.splitlines() if line.startswith("R ")]
    return rects

rects = probe()
if len(rects) != 11:
    print("FAIL probe: %d rectangles" % len(rects))
    print("%s: FAIL" % test_name)
    sys.exit(1)
cw = rects[1][0] - rects[0][0]
top = int(rects[0][1]) + 1
rtl = rects[2:]

def cell(i, color, line=0, x0=0):
    # A point over the glyphs in character i of line.
    return (x0 + i * cw + cw / 2, top + line * 60, color)

X10 = '<p id="t">XXXXXXXXXX</p>'
a16 = "H('a',R(t('t'),1,t('t'),6));"
ab = "H('a',R(t('t'),1,t('t'),6));H('b',R(t('t'),4,t('t'),9));"

# 1. One range.
same("1 one range", render("c1", X10, a16),
     render("r1", '<p>X<i class="y">XXXXX</i>XXXX</p>'))

# 2. A later highlight paints over an earlier one.
at("2 registration order", render("c2", X10, ab),
   [cell(0, WHITE), cell(1, YELLOW), cell(3, YELLOW), cell(4, BLUE), cell(5, BLUE), cell(8, BLUE), cell(9, WHITE)])

# 3. A lower priority goes under.
same("3 priority", render("c3", X10, ab + "CSS.highlights.get('b').priority=-1;"),
     render("r3", '<p>X<i class="y">XXXXX</i><i class="b">XXX</i>X</p>'))

# 4. A translucent highlight over an opaque one.
same("4 translucent over", render("c4", X10, "H('a',R(t('t'),1,t('t'),6));H('h',R(t('t'),4,t('t'),9));"),
     render("r4", '<p>X<i class="y">XXX<i class="hb">XX</i></i><i class="hb">XXX</i>X</p>'))

# 5. The ranges of one highlight paint once where they overlap.
at("5 overlapping ranges", render("c5", X10, "H('h',R(t('t'),1,t('t'),4),R(t('t'),2,t('t'),6));"),
   [cell(0, WHITE), cell(1, HALF_BLUE), cell(2, HALF_BLUE), cell(3, HALF_BLUE), cell(5, HALF_BLUE), cell(6, WHITE)])

# 6. Fragments of other fonts, each at its own height.
small = '<b style="font:20px/60px monospace">'
same("6 across boxes", render("c6", '<p id="p">XX' + small + 'XX</b>XX</p>',
                              "var p=document.getElementById('p');H('a',R(p.childNodes[0],1,p.childNodes[2],1));"),
     render("r6", '<p>X<i class="y">X</i>' + small + '<i class="y">XX</i></b><i class="y">X</i>X</p>'))

# 7. A range whose ends are an element's.
at("7 element ends", render("c7", '<p id="p">XXX<b>XXX</b></p>',
                            "var p=document.getElementById('p');H('a',R(p,0,p,1));"),
   [cell(0, YELLOW), cell(2, YELLOW), cell(3, WHITE), cell(5, WHITE)])

# 8. Ranges that hold nothing: offsets past the text, ends the wrong way round, an end out of the document or in another tree.
lines = ''.join('<p id="p%d">XXXXX</p>' % n for n in range(1, 7)) + '<div id="host"></div>'
script = ("var sr=document.getElementById('host').attachShadow({mode:'open'});sr.innerHTML='<i>XXXXX</i>';"
          "var other=document.createTextNode('abc');"
          "H('a',S(t('p1'),0,t('p1'),10),S(t('p2'),4,t('p2'),1),S(t('p3'),0,other,2),"
          "S(t('p4'),0,sr.firstChild.firstChild,2),S(t('p5'),1,t('p5'),3),S(t('p6'),1,t('p1'),3));")
data = render("c8", lines, script, height=420)
points = [cell(i, WHITE, line) for line in (0, 1, 2, 3, 5) for i in range(5)]
points += [cell(0, WHITE, 4), cell(1, YELLOW, 4), cell(2, YELLOW, 4), cell(3, WHITE, 4)]
at("8 ranges holding nothing", data, points)

# 9. A wrapped line: the white space at its end is not painted.
at("9 wrapped", render("c9", '<p id="t" style="width:200px">XXXX XXX XXXX</p>', "H('a',R(t('t'),2,t('t'),11));"),
   [cell(1, WHITE), cell(2, YELLOW), cell(4, YELLOW), cell(7, YELLOW), cell(8, WHITE),
    cell(0, YELLOW, 1), cell(1, YELLOW, 1), cell(2, WHITE, 1)])

# 10. Justified white space is painted.
data = render("c10", '<p id="t" style="width:300px;text-align:justify">XX XX XX XXXXXXX</p>',
              "H('a',R(t('t'),0,t('t'),8));")
at("10 justified", data, [(x, top, YELLOW) for x in range(2, 298, 4)])

# 11. Right to left: the third to the fifth character from the right.
data = render("c11", '<p id="r" dir="rtl" style="width:400px">\u05d0\u05d1\u05d2\u05d3\u05d4 XYZ</p>',
              "H('a',R(t('r'),2,t('r'),5));")
def rtl_point(i, color):
    return (rtl[i][0] + rtl[i][2] / 2, top, color)
check("11 order", rtl[2][0] > rtl[3][0] > rtl[4][0] > rtl[8][0], "the characters are not right to left")
at("11 right to left", data, [rtl_point(0, WHITE), rtl_point(1, WHITE), rtl_point(2, YELLOW), rtl_point(3, YELLOW),
                             rtl_point(4, YELLOW), rtl_point(5, WHITE), rtl_point(6, WHITE)])

# 12. A vertical line.
same("12 vertical", render("c12", '<p id="t" style="writing-mode:vertical-rl;height:300px">XXXXXXXXXX</p>', a16, height=320),
     render("r12", '<p style="writing-mode:vertical-rl;height:300px">X<i class="y">XXXXX</i>XXXX</p>', height=320))

# 13. In a faded span.
same("13 opacity", render("c13", '<p><span id="t" style="opacity:.5">XXXXXXXXXX</span></p>', a16),
     render("r13", '<p><span style="opacity:.5">X<i class="y">XXXXX</i>XXXX</span></p>'))

# 14. Under text that is not seen.
same("14 transparent text", render("c14", '<p id="t" style="color:transparent">XXXXXXXXXX</p>', a16),
     render("r14", '<p style="color:transparent">X<i class="y">XXXXX</i>XXXX</p>'))

# 15. Hidden and not displayed text paints nothing.
data = render("c15", '<p><span id="t" style="visibility:hidden">XXXXX</span>XXXXX</p><p id="n" style="display:none">XXXXX</p>',
              "H('a',R(t('t'),0,t('t'),5),R(t('n'),0,t('n'),5));")
at("15 hidden", data, [cell(i, WHITE, line) for line in (0, 1) for i in range(5)])

# 16. user-select:none does not keep the highlight out.
at("16 user-select none", render("c16", '<p id="t" style="user-select:none">XXXXXXXXXX</p>', a16),
   [cell(0, WHITE), cell(1, YELLOW), cell(5, YELLOW), cell(6, WHITE)])

# 17. Of seventeen highlights at one place the lowest is left out; of sixteen none is.
style = '::highlight(h0),::highlight(g0){background-color:#f00}'
for n in range(1, 17):
    style += '::highlight(h%d),::highlight(g%d){background-color:rgba(0,0,0,0)}' % (n, n)
script = ("for(var n=0;n<17;n++){H('h'+n,R(t('t'),1,t('t'),6)).priority=n;}"
          "for(var n=0;n<16;n++){H('g'+n,R(t('u'),1,t('u'),6)).priority=n;}")
data = render("c17", '<p id="t">XXXXXXXXXX</p><p id="u">XXXXXXXXXX</p>', script, style)
at("17 sixteen layers", data, [cell(1, WHITE), cell(5, WHITE), cell(1, RED, 1), cell(5, RED, 1), cell(6, WHITE, 1)])

# 18. The background goes over the text's shadow and under its glyphs.
body = '<p id="t" style="white-space:pre;text-shadow:%dpx 0 0 #f00">XX        X</p>' % (8 * cw)
def shadowed(data):
    return sum(1 for y in range(top - 1, top + 39) for x in range(int(8 * cw), int(10 * cw))
               if pixel(data, x, y)[0] > 200 and pixel(data, x, y)[1] < 60)
def inked(data):
    return sum(1 for y in range(top - 1, top + 39) for x in range(int(cw))
               if max(pixel(data, x, y)) < 60)
plain = render("r18", body)
data = render("c18", body, "H('a',R(t('t'),0,t('t'),10));")
check("18 shadow without highlight", shadowed(plain) > 0, "no shadow to cover")
check("18 over the shadow", shadowed(data) == 0, "%d shadow pixels left" % shadowed(data))
check("18 under the text", inked(data) > 0, "no glyph seen")
at("18 ground", data, [cell(8, YELLOW), cell(9, YELLOW), cell(10, WHITE)])

# Inherited from the elements above: the nearest rule of a property wins, and a property none gives stays.
GREEN = (0, 255, 0)
LIGHT_GREEN = (136, 255, 136)
ORANGE = (255, 204, 136)
nested = '<div><p id="t">XXXXX</p></div>'
n5 = "H('n',R(t('t'),0,t('t'),5));"
for case, rules, color in (("inherit-1", "div::highlight(n){background:#0f0}", GREEN),
                           ("inherit-2", "div::highlight(n){background:#0f0}p::highlight(n){background:#8f8}", LIGHT_GREEN),
                           ("inherit-3", "div::highlight(n){background:#0f0}p::highlight(n){color:red}", GREEN),
                           ("inherit-4", "p{--x:#fc8}p::highlight(n){background:var(--x)}", ORANGE),
                           ("inherit-4-color", "p{--x:#fc8}p::highlight(n){background-color:var(--x)}", ORANGE)):
    at(case, render(case, nested, n5, rules), [cell(i, color) for i in range(5)])

# getComputedStyle gives the same colors, and a shorthand waiting for var() gives the highlight no image.
path = write("computed", nested,
             "function c(n){var s=getComputedStyle(document.getElementById('t'),'::highlight('+n+')');"
             "console.log('C',n,s.backgroundColor.replace(/ /g,''),s.backgroundImage.replace(/ /g,''))}"
             "c('s');c('l');c('i')",
             "p{--x:#fc8;--y:linear-gradient(#000,#000) #fc8}p::highlight(s){background:var(--x)}"
             "p::highlight(l){background-color:var(--x)}p::highlight(i){background:var(--y)}")
out = subprocess.run([browser, "--run", "--settle-ms=300", path], cwd=work, capture_output=True,
                     timeout=60).stdout.decode("utf-8", "replace")
got = [line.split()[1:] for line in out.splitlines() if line.startswith("C ")]
orange = "rgb(255,204,136)"
check("inherit-4 computed", got == [["s", orange, "none"], ["l", orange, "none"], ["i", orange, "none"]], "%r" % (got,))

# A text slotted into a shadow tree inherits from its element in the light tree.
at("inherit-5 slot", render("inherit5", '<div id="t">XXXXX</div>',
                            "document.getElementById('t').attachShadow({mode:'open'}).innerHTML='<slot></slot>';" + n5,
                            "#t{font:40px/60px monospace}div::highlight(n){background:#0f0}"),
   [cell(i, GREEN) for i in range(5)])

# The parts of a ligature are cut evenly between its characters.
colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0), (0, 255, 255), (255, 0, 255), (255, 128, 0),
          (128, 0, 255), (0, 128, 255), (128, 255, 0), (255, 0, 128), (0, 255, 128), (128, 128, 0)]
rules = ''.join('::highlight(c%d){background-color:rgb(%d,%d,%d)}' % ((i,) + c) for i, c in enumerate(colors))
data = render("inherit6", '<p id="t" style="font-family:sans-serif">office affine</p>',
              "for(var i=0;i<13;i++)H('c'+i,R(t('t'),i,t('t'),i+1));", rules)
row = [pixel(data, x, top + 36) for x in range(W)]
extents = []
for color in colors:
    xs = [x for x in range(W) if near(row[x], color)]
    extents.append((min(xs), max(xs) + 1) if xs else None)
check("inherit-6 widths", all(e is not None and e[1] - e[0] >= 1 for e in extents), "%r" % (extents,))
check("inherit-6 neighbours", all(a is not None and b is not None and abs(b[0] - a[1]) <= 1
                                  for a, b in zip(extents, extents[1:])), "%r" % (extents,))

# A lam and an alef are one glyph in any Arabic font: each takes half of it, the lam the right one.
data = render("inherit6-lam", '<p id="t" style="font-family:sans-serif">\u0644\u0627</p>',
              "H('c0',R(t('t'),0,t('t'),1));H('c1',R(t('t'),1,t('t'),2));", rules)
halves = []
for color in colors[:2]:
    xs = [x for x in range(W) if near(pixel(data, x, top + 36), color)]
    halves.append((min(xs), max(xs) + 1) if xs else None)
check("inherit-6 lam alef", None not in halves and abs((halves[0][1] - halves[0][0]) - (halves[1][1] - halves[1][0])) <= 1
      and abs(halves[1][1] - halves[0][0]) <= 1, "%r" % (halves,))

# A rule of an element many levels up reaches the text (boxes are laid out 256 deep); three thousand levels up it
# paints nothing to see, but the walk up them ends well.
def deep(case, levels):
    script = ("var e=document.getElementById('o');for(var k=0;k<%d;k++){var d=document.createElement('div');"
              "e.appendChild(d);e=d;}e.textContent='XXXXX';H('n',R(e.firstChild,0,e.firstChild,5));" % levels)
    return render(case, '<div id="o"></div><p>XXXXX</p>', script + "H('a',R(document.getElementsByTagName('p')[0].firstChild,0,"
                  "document.getElementsByTagName('p')[0].firstChild,5));",
                  "#o{font:40px/60px monospace}#o::highlight(n){background:#0f0}")

at("inherit-7 deep", deep("inherit7", 200), [cell(i, GREEN) for i in range(5)])
at("inherit-7 very deep", deep("inherit7-3000", 3000), [cell(i, YELLOW) for i in range(5)])

# An iframe's document paints the ranges of its own registry, with its own styles.
def inner(body, script="", style=""):
    text = '<!DOCTYPE html><meta charset="utf-8"><style>' + STYLE + style + '</style>' + body
    if script:
        text += '<script>' + SCRIPT + script + '</script>'
    return text

def frame(document):
    return ('<iframe style="display:block;border:0;width:600px;height:60px" srcdoc="%s"></iframe>'
            % html.escape(document, quote=True))

data = render("frame1", frame(inner(X10, a16)))
at("frame-1 iframe", data, [cell(0, WHITE), cell(1, YELLOW), cell(5, YELLOW), cell(6, WHITE)])
data = render("frame2", X10 + frame(inner(X10, "H('a',R(t('t'),4,t('t'),9));", "::highlight(a){background-color:#00f}")), a16)
at("frame-2 own colors", data,
   [cell(1, YELLOW), cell(5, YELLOW), cell(6, WHITE), cell(8, WHITE),
    cell(1, WHITE, 1), cell(4, BLUE, 1), cell(8, BLUE, 1), cell(9, WHITE, 1)])
data = render("frame3", frame(inner(X10, "H('b',R(t('t'),7,t('t'),9));")) + '<p id="u">XXXXX</p>',
              "setTimeout(function(){var n=document.getElementsByTagName('iframe')[0].contentDocument.getElementById('t')"
              ".firstChild;H('a',R(n,1,n,6),R(t('u'),0,t('u'),1))},100)")
at("frame-3 parent's registry", data,
   [cell(1, WHITE), cell(5, WHITE), cell(7, BLUE), cell(8, BLUE), cell(0, YELLOW, 1), cell(1, WHITE, 1)])
data = render("frame4", frame(inner(frame(inner(X10, a16)))))
at("frame-4 nested iframe", data, [cell(0, WHITE), cell(1, YELLOW), cell(5, YELLOW), cell(6, WHITE)])

# 19. The painting's time grows about as the highlights do: twice the paragraphs and ranges take at most three times as long.
def paint_time(case, paragraphs):
    body = '<p style="font:16px/20px monospace">abcdefghij klmnopqrst uvwxyz</p>' * paragraphs
    path = write(case, body, "var h=H('a');var ps=document.getElementsByTagName('p');for(var k=0;k<ps.length;k++){"
                 "var n=ps[k].firstChild;for(var j=0;j<5;j++)h.add(R(n,j*5,n,j*5+3));}")
    best = None
    for run in range(3):
        out = subprocess.run([browser, "--render", "--stats", "--settle-ms=300", "--output=" + os.path.join(work, case + ".ppm"),
                              "--width=%d" % W, "--height=200", path], cwd=work, capture_output=True, timeout=120)
        text = (out.stdout + out.stderr).decode("utf-8", "replace")
        times = [int(word.split("=")[1]) for line in text.splitlines() if line.startswith("ZBROWSER STATS drawn")
                 for word in line.split() if word.startswith("paint.us=")]
        if times and (best is None or times[-1] < best):
            best = times[-1]
    return best

few = paint_time("t2000", 2000)
many = paint_time("t4000", 4000)
check("19 time", few is not None and many is not None and many <= 3 * few,
      "paint.us %r for 10000 ranges, %r for 20000" % (few, many))
print("paint.us: %r for 10000 ranges, %r for 20000" % (few, many))

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
