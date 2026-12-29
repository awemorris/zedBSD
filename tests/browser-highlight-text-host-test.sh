#!/bin/sh
# Checks the painting of the text of ::highlight() ranges (CSS Custom Highlight
# API): the ranges' colors, shadows and lines, their order among highlights,
# what they do to the element's stroke and lines, right-to-left and vertical
# text, and the time of many parts of one text.
# Last line: browser-highlight-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-highlight-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-highlight-text}
name=browser-highlight-text-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" "$name" <<'PY'
import os, subprocess, sys, time

browser, work, test_name = sys.argv[1:4]
W = 640
failed = 0

STYLE = ('html,body{margin:0;padding:0;background:#fff;color:#000}'
         'p{margin:0;font:40px/60px monospace}'
         'i{font-style:normal}')

# The script's helpers: a text's node, a range, and a highlight registered by name.
SCRIPT = ('function t(id){return document.getElementById(id).firstChild}'
          'function R(a,i,b,j){var r=new Range();r.setStart(a,i);r.setEnd(b,j);return r}'
          'function H(n){var h=new Highlight();for(var k=1;k<arguments.length;k++)h.add(arguments[k]);'
          'CSS.highlights.set(n,h);return h}')

# The highlights of the cases, by what they give.
A = '::highlight(a){background:#ff0;color:#f00}'
HALF = '::highlight(b){background:rgba(0,0,255,.5)}'
GROUND = '::highlight(h){background:#0f0}'
BLUE_TEXT = '::highlight(e){color:#00f}'
SHADOW = '::highlight(c){text-shadow:6px 6px #0c0}'
BLUR = '::highlight(c){text-shadow:4px 4px 6px #0c0}'
YELLOW_GROUND = '::highlight(b){background:#ff0}'
LINE = '::highlight(d){text-decoration:underline #f0f 4px}'
PLAIN_LINE = '::highlight(u){text-decoration:underline}'
WAVY = '::highlight(w),::highlight(v){text-decoration:underline wavy #f0f}'
STROKE = '-webkit-text-stroke:2px #0a0;-webkit-text-fill-color:#0ff'

def write(case, body, script="", style=""):
    path = os.path.join(work, case + ".html")
    with open(path, "w") as f:
        f.write('<!DOCTYPE html><meta charset="utf-8"><style>' + STYLE + style + '</style>' + body)
        if script:
            f.write('<script>' + SCRIPT + script + '</script>')
    return path

def render(case, body, script="", style="", height=120, limit=60):
    path = write(case, body, script, style)
    ppm = os.path.join(work, case + ".ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    subprocess.run([browser, "--render", "--settle-ms=300", "--output=" + ppm,
                    "--width=%d" % W, "--height=%d" % height, path],
                   cwd=work, capture_output=True, timeout=limit)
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

def beside(label, data, reference, edges):
    # As same, but for the columns at the edges between the parts, where a neighbour's stroke is cut.
    wrong = [i // 3 % W for i in range(0, len(data), 3)
             if max(abs(data[i + k] - reference[i + k]) for k in range(3)) > 8
             and not any(abs(i // 3 % W - e) <= 2 for e in edges)]
    check(label, not wrong and len(data) == len(reference), "differs at columns %r" % sorted(set(wrong))[:8])

def count(data, left, right, top, bottom, wanted):
    return sum(1 for y in range(int(top), int(bottom)) for x in range(int(left), int(right))
               if wanted(pixel(data, x, y)))

def probe():
    # The advance of a character, and the place of each character of a right-to-left line.
    path = write("probe", '<p id="t">XXXXXXXXXX</p>', "function r(n,i){var b=R(n,i,n,i+1).getClientRects()[0];"
                 "console.log('R',b.left,b.top,b.width,b.height)}r(t('t'),0);r(t('t'),1);"
                 "document.body.innerHTML='<p id=r dir=rtl style=width:400px>\u05d0\u05d1\u05d2\u05d3\u05d4 XYZ</p>';"
                 "for(var i=0;i<9;i++)r(t('r'),i)")
    out = subprocess.run([browser, "--run", "--settle-ms=300", "--width=%d" % W, "--height=200", path],
                         cwd=work, capture_output=True, timeout=60).stdout.decode("utf-8", "replace")
    return [[float(v) for v in line.split()[1:5]] for line in out.splitlines() if line.startswith("R ")]

rects = probe()
if len(rects) != 11:
    print("FAIL probe: %d rectangles" % len(rects))
    print("%s: FAIL" % test_name)
    sys.exit(1)
cw = rects[1][0] - rects[0][0]
rtl = rects[2:]

X10 = '<p id="t">XXXXXXXXXX</p>'
def one(name, i, j):
    return "H('%s',R(t('t'),%d,t('t'),%d));" % (name, i, j)

def i(style, text):
    return '<i style="%s">%s</i>' % (style, text)

red = "background:#ff0;color:#f00"
half = "background:rgba(0,0,255,.5)"

# 1. A color and a background: no black is left at the glyphs' edges.
same("1 color", render("c1", X10, one('a', 1, 6), A),
     render("r1", '<p>X' + i(red, 'XXXXX') + 'XXXX</p>'))

# 2. The color of the highest highlight that declares one.
same("2 color under a ground", render("c2", X10, one('a', 1, 6) + one('b', 4, 9), A + HALF),
     render("r2", '<p>X' + i(red, 'XXX' + i(half, 'XX')) + i(half, 'XXX') + 'X</p>'))

# 3. A color over another highlight's background; where it alone is, the background is the element's.
same("3 color over a ground", render("c3", X10, one('h', 1, 6) + one('e', 3, 8), GROUND + BLUE_TEXT),
     render("r3", '<p>X' + i("background:#0f0", 'XX' + i("color:#00f", 'XXX')) + i("color:#00f", 'XX') + 'XX</p>'))

# 4. A shadow alone: the text keeps its color.
same("4 shadow", render("c4", X10, one('c', 4, 9), SHADOW),
     render("r4", '<p>XXXX' + i("text-shadow:6px 6px #0c0", 'XXXXX') + 'X</p>'))

# 5. A shadow over a lower highlight's background and under the glyphs.
shadow = "text-shadow:6px 6px #0c0"
same("5 shadow over a ground", render("c5", X10, one('a', 1, 6) + one('c', 4, 9), A + SHADOW),
     render("r5", '<p>X' + i(red, 'XXX' + i(shadow, 'XX')) + i(shadow, 'XXX') + 'X</p>'))

# 6. A higher highlight's background covers a lower one's shadow.
data = render("c6", X10, one('c', 1, 6) + one('b', 4, 9), SHADOW + YELLOW_GROUND)
green = lambda p: near(p, (0, 204, 0))
check("6 shadow under a ground", count(data, cw, 4 * cw, 0, 60, green) > 0 and
      count(data, 4 * cw + 1, 9 * cw - 1, 0, 60, green) == 0,
      "%d green seen before 4, %d under the ground" % (count(data, cw, 4 * cw, 0, 60, green),
                                                       count(data, 4 * cw + 1, 9 * cw - 1, 0, 60, green)))

# 7. A blurred shadow.
same("7 blurred shadow", render("c7", X10, one('c', 1, 6), BLUR),
     render("r7", '<p>X' + i("text-shadow:4px 4px 6px #0c0", 'XXXXX') + 'XXXX</p>'))

# 8. An underline of the highlight.
same("8 underline", render("c8", X10, one('d', 1, 6), LINE),
     render("r8", '<p>X' + i("text-decoration:underline #f0f 4px", 'XXXXX') + 'XXXX</p>'))

# The row of an underline: the lowest one dark all across the line.
data = render("underline", '<p style="text-decoration:underline">XXXXXXXXXX</p>')
rows = [y for y in range(60) if all(max(pixel(data, x, y)) < 60 for x in range(2, int(10 * cw) - 2))]
line_y = rows[len(rows) // 2] if rows else 0
check("underline row", bool(rows), "no underline seen")

def under(k, color):
    return (k * cw + cw / 2, line_y, color)

WHITE = (255, 255, 255)
BLACK = (0, 0, 0)
RED = (255, 0, 0)
GREEN = (0, 136, 0)

# 9. A line without a color takes the text's color where it is.
at("9 line in the text's color", render("c9", X10, one('u', 1, 6) + one('a', 3, 8), PLAIN_LINE + A),
   [under(0, WHITE), under(1, BLACK), under(2, BLACK), under(3, RED), under(5, RED), under(6, (255, 255, 0))])

# 10. The element's own line takes the highlight's color.
at("10 element's line", render("c10", '<p id="t" style="text-decoration:underline #080 4px">XXXXXXXXXX</p>',
                               one('a', 1, 6), A),
   [under(0, GREEN), under(1, RED), under(3, RED), under(5, RED), under(6, GREEN), under(9, GREEN)])

# 11. A background alone takes away the element's stroke and fill color.
stroked = '<p id="t" style="%s">XXXXXXXXXX</p>' % STROKE
beside("11 stroke under a ground", render("c11", stroked, one('b', 1, 6), YELLOW_GROUND),
       render("r11", '<p style="%s">X' % STROKE +
              i("-webkit-text-stroke:0;-webkit-text-fill-color:#000;background:#ff0", 'XXXXX') + 'XXXX</p>'), [cw, 6 * cw])

# 12. A color over a stroked text has no stroke.
beside("12 stroke under a color", render("c12", stroked, one('a', 1, 6), A),
       render("r12", '<p style="%s">X' % STROKE +
              i("-webkit-text-stroke:0;-webkit-text-fill-color:#f00;" + red, 'XXXXX') + 'XXXX</p>'), [cw, 6 * cw])

# 13. A wavy line runs on unbroken where one highlight ends and the next begins.
same("13 wavy", render("c13", X10, one('w', 1, 6) + one('v', 6, 9), WAVY),
     render("r13", X10, one('w', 1, 9), WAVY))

# 14. In a faded span.
faded = '<p><span id="t" style="opacity:.5">XXXXXXXXXX</span></p>'
same("14 opacity", render("c14", faded, one('a', 1, 6) + one('d', 1, 6), A + LINE),
     render("r14", '<p><span style="opacity:.5">X' + i(red + ";text-decoration:underline #f0f 4px", 'XXXXX') +
            'XXXX</span></p>'))

# 15. Right to left: the third to the fifth character from the right.
data = render("c15", '<p id="r" dir="rtl" style="width:400px">\u05d0\u05d1\u05d2\u05d3\u05d4 XYZ</p>',
              "H('a',R(t('r'),2,t('r'),5));", A)
def inside(k, wanted):
    left, top, width, height = rtl[k]
    return count(data, left + 2, left + width - 2, top, top + height, wanted)
reds = lambda p: p[0] > 160 and p[1] < 90 and p[2] < 90
blacks = lambda p: max(p) < 90
check("15 right to left", all(inside(k, reds) > 0 and inside(k, blacks) == 0 for k in (2, 3, 4)) and
      all(inside(k, reds) == 0 and inside(k, blacks) > 0 for k in (0, 1, 6, 7, 8)),
      "red %r, black %r" % ([inside(k, reds) for k in range(9)], [inside(k, blacks) for k in range(9)]))

# 16. A vertical line.
vertical = 'writing-mode:vertical-rl;height:300px'
same("16 vertical", render("c16", '<p id="t" style="%s">XXXXXXXXXX</p>' % vertical, one('a', 1, 6) + one('d', 1, 6),
                           A + LINE, height=320),
     render("r16", '<p style="%s">X' % vertical + i(red + ";text-decoration:underline #f0f 4px", 'XXXXX') + 'XXXX</p>',
            height=320))

# 17. The ink of slanted glyphs past the fragment's ends and past the part is kept.
slanted = '<p id="t" style="font-style:italic;margin-left:40px">ffff</p>'
plain = render("r17", slanted)
data = render("c17", slanted, one('e', 1, 2), BLUE_TEXT)
changed = [(x, y) for y in range(60) for x in range(W)
           if not (40 + cw <= x < 40 + 2 * cw) and pixel(data, x, y) != pixel(plain, x, y)]
lost = [(x, y) for y in range(60) for x in range(W)
        if max(pixel(plain, x, y)) < 90 and min(pixel(data, x, y)) > 240]
check("17 slanted ink", not changed and not lost and count(data, 40 + cw, 40 + 2 * cw, 0, 60,
                                                          lambda p: p[2] > 160 and p[0] < 90) > 0,
      "%d pixels changed beside the part, %d lost: %r" % (len(changed), len(lost), (changed + lost)[:4]))

# 18. Five thousand parts of one long word are painted in good time.
start = time.monotonic()
render("c18", '<p id="t" style="font:16px/20px monospace">' + 'x' * 10000 + '</p>',
       "var h=H('a');var n=t('t');for(var k=0;k<10000;k+=2)h.add(R(n,k,n,k+1));", A, limit=120)
took = time.monotonic() - start
check("18 time", took <= 10.0, "%.1f s" % took)
print("time: %.1f s for 5000 parts of one word" % took)

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
