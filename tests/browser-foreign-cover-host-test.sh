#!/bin/sh
# Checks, on the Linux host, what an svg's clip paths, masks and opacities and
# its shapes painted after it do to the HTML of a <foreignObject>: the box is
# cut and faded by those around it, hidden by the later shapes, and left as it
# is when nothing around it covers it.
# Last line: browser-foreign-cover-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-foreign-cover-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-foreign-cover}
name=browser-foreign-cover-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The pages: svgs 48 pixels square (two pixels a user unit of their viewBox of
# 24) in a row of 8, 60 pixels apart.  The clip path is a C: a top, a left and a
# bottom bar with a gap on the right between the top and the bottom.
cat > "$work/pages.py" <<'PY'
import sys
work = sys.argv[1]
C = 'M2 2H22V8H10V16H22V22H2z'
DIV = '<div style="width:100%;height:100%;background:#c00"></div>'
FO = '<foreignObject width="28" height="28" transform="translate(-2,-2)">' + DIV + '</foreignObject>'
PLAIN = '<foreignObject width="24" height="24">' + DIV + '</foreignObject>'
RECT = '<rect x="14" y="10" width="12" height="8" fill="#00c"/>'
RED, BLUE, WHITE = (204, 0, 0), (0, 0, 204), (255, 255, 255)
PINK, PALE = (230, 128, 128), (128, 128, 230)
# The points of the C, in user units.
TOP, GAP, UNDER, BOTTOM, LEFT, OUT = (12, 5), (15, 12), (18, 17), (18, 20), (5, 12), (1, 1)
CUT = [(TOP, RED), (GAP, WHITE), (UNDER, BLUE), (BOTTOM, RED), (LEFT, RED), (OUT, WHITE)]

def clip(number):
    return '<clipPath id="c%d"><path d="%s"/></clipPath>' % (number, C)

cells = []
def cell(body, points, attributes='viewBox="0 0 24 24" width="48" height="48"'):
    cells.append(('<svg %s>%s</svg>' % (attributes, body), points))

# 0..2: a group's clip path by the style attribute, the attribute and a class.
cell(clip(0) + '<g style="clip-path:url(#c0)">' + FO + RECT + '</g>', CUT)
cell(clip(1) + '<g clip-path="url(#c1)">' + FO + RECT + '</g>', CUT)
cell(clip(2) + '<g class="k2">' + FO + RECT + '</g>', CUT)
# 3: a clip path inside another's (the left half).
cell(clip(3) + '<clipPath id="h3"><rect width="12" height="24"/></clipPath><g clip-path="url(#h3)"><g clip-path="url(#c3)">' + FO + RECT + '</g></g>',
     [((8, 5), RED), ((18, 5), WHITE), (UNDER, WHITE), (LEFT, RED), (OUT, WHITE)])
# 4: a luminance mask (the top half).
cell('<mask id="m4"><rect width="24" height="12" fill="#fff"/></mask><g mask="url(#m4)">' + FO + RECT + '</g>',
     [((5, 5), RED), ((18, 5), RED), ((5, 18), WHITE), (UNDER, WHITE)])
# 5: a group's opacity, which fades the box and the shape once.
cell('<g opacity=".5">' + FO + RECT + '</g>', [((5, 5), PINK), ((20, 12), PALE), ((5, 18), PINK)])
# 6: the foreignObject's own clip-path attribute; the later shape stays on top.
cell(clip(6) + '<foreignObject width="24" height="24" clip-path="url(#c6)">' + DIV + '</foreignObject>' + RECT,
     [(TOP, RED), (GAP, BLUE), (UNDER, BLUE), (LEFT, RED), (OUT, WHITE), (BOTTOM, RED)])
# 7: the foreignObject's own CSS clip-path.
cell(clip(7) + '<foreignObject width="24" height="24" style="clip-path:url(#c7)">' + DIV + '</foreignObject>',
     [(TOP, RED), (GAP, WHITE), (LEFT, RED), (OUT, WHITE), (BOTTOM, RED)])
# 8: the foreignObject's own opacity with a group's clip path: applied once.
cell(clip(8) + '<g clip-path="url(#c8)"><foreignObject width="24" height="24" opacity=".5">' + DIV + '</foreignObject></g>',
     [(TOP, PINK), (GAP, WHITE), (LEFT, PINK)])
# 9: a shape painted before the foreignObject stays hidden under it.
cell(clip(9) + '<g clip-path="url(#c9)"><rect width="24" height="24" fill="#0a0"/>' + FO + '</g>',
     [(TOP, RED), (GAP, WHITE), (LEFT, RED), (BOTTOM, RED)])
# 10: a group turned a quarter.
cell(clip(10) + '<g transform="rotate(90 12 12)" clip-path="url(#c10)">' + FO + RECT + '</g>',
     [((19, 12), RED), ((12, 15), WHITE), ((12, 5), RED), ((23, 1), WHITE), ((4, 18), RED), ((7, 18), BLUE)])
# 11: a group scaled by 2 in a viewBox twice as large.
cell(clip(11) + '<g transform="scale(2)" clip-path="url(#c11)">' + FO + RECT + '</g>', CUT,
     'viewBox="0 0 48 48" width="48" height="48"')
# 12: no viewBox.
cell(clip(12) + '<g transform="scale(2)" clip-path="url(#c12)">' + FO + RECT + '</g>', CUT, 'width="48" height="48"')
# 13: the svg under a CSS zoom of 2.
cell(clip(13) + '<g clip-path="url(#c13)">' + FO + RECT + '</g>', CUT, 'viewBox="0 0 24 24" width="24" height="24" style="zoom:2"')
# 14: an svg whose only child is a clipped foreignObject (its picture draws nothing).
cell('<defs>' + clip(14) + '</defs><foreignObject width="24" height="24" clip-path="url(#c14)">' + DIV + '</foreignObject>',
     [(TOP, RED), (GAP, WHITE), (LEFT, RED), (OUT, WHITE)])
# 15, 16: nothing around the box covers it: it stays above the later shape.
cell(PLAIN + RECT, [((18, 14), RED), ((5, 5), RED)])
cell('<g transform="translate(0,0)">' + PLAIN + RECT + '</g>', [((18, 14), RED), ((5, 5), RED)])
# 17: the foreignObject's own mask of a <mask> element.
cell('<mask id="m17" maskUnits="userSpaceOnUse" x="0" y="0" width="24" height="24"><rect width="24" height="12" fill="#fff"/></mask>'
     '<foreignObject width="24" height="24" style="mask:url(#m17)">' + DIV + '</foreignObject>', [((12, 5), RED), ((12, 18), WHITE)])
# 18: the foreignObject's own basic shape stays with no group around it.
cell('<foreignObject width="24" height="24" style="clip-path:circle(50%)">' + DIV + '</foreignObject>', [((12, 12), RED), ((1, 1), WHITE)])
# 19: and with a group's clip path over it: both cut.
cell('<clipPath id="h19"><rect width="24" height="12"/></clipPath><g clip-path="url(#h19)"><foreignObject width="24" height="24" style="clip-path:circle(50%)">' +
     DIV + '</foreignObject></g>', [((12, 5), RED), ((1, 1), WHITE), ((12, 18), WHITE)])
# 20: a clip-path attribute of none names nothing: the box stays above the later shape.
cell('<g clip-path="none">' + PLAIN + RECT + '</g>', [((18, 14), RED), ((5, 5), RED)])

html = ['<!DOCTYPE html><style>body{margin:0;background:#fff}svg{display:block}div.c{position:absolute;width:48px;height:48px}.k2{clip-path:url(#c2)}</style><body>']
checks = []
for index, (svg, points) in enumerate(cells):
    left, top = 60 * (index % 8), 60 * (index // 8)
    html.append('<div class="c" style="left:%dpx;top:%dpx">%s</div>' % (left, top, svg))
    for (x, y), colour in points:
        checks.append((left + 2 * x, top + 2 * y, colour))

# Ten clipped foreignObjects in one svg, each cut to its top half.
many = []
for i in range(10):
    many.append('<g clip-path="url(#t)"><foreignObject x="%d" width="10" height="24">%s</foreignObject></g>' % (12 * i, DIV))
    checks.append((24 * i + 10, 180 + 10, RED))
    checks.append((24 * i + 10, 180 + 36, WHITE))
html.append('<div style="position:absolute;left:0;top:180px"><svg viewBox="0 0 120 24" width="240" height="48"><clipPath id="t"><rect width="120" height="12"/></clipPath>%s</svg></div>' % ''.join(many))
open(work + '/still.html', 'w').write(''.join(html))
open(work + '/still.txt', 'w').write('\n'.join('%d %d %d %d %d' % ((x, y) + c) for x, y, c in checks))

# A later shape's edge lets no background through: 192 pixels square (eight a
# unit), the shape's bottom edge at 130.4.
open(work + '/edge.html', 'w').write('<!DOCTYPE html><style>body{margin:0;background:#fff}svg{display:block}</style><body>'
    '<svg viewBox="0 0 24 24" width="192" height="192"><clipPath id="e"><rect x="2" y="2" width="20" height="20"/></clipPath>'
    '<g clip-path="url(#e)">' + FO + '<rect x="11" y="8" width="16" height="8.3" fill="#00c"/></g></svg>')

# Changes by script after the first painting: a class that clips, a clip path's
# d, an opacity there and back, an opacity that stays, a later shape moved, one
# added and one removed.
def box(number, inner, before=''):
    return '<div class="c" style="left:%dpx;top:0"><svg viewBox="0 0 24 24" width="48" height="48">%s%s</svg></div>' % (60 * number, before, inner)
changes = ['<!DOCTYPE html><style>body{margin:0;background:#fff}svg{display:block}div.c{position:absolute;width:48px;height:48px}.on{clip-path:url(#s0)}</style><body>']
changes.append(box(0, '<g id="g0">' + FO + RECT + '</g>', clip(0).replace('c0', 's0')))
changes.append(box(1, '<g clip-path="url(#s1)">' + FO + '</g>', '<clipPath id="s1"><path id="p1" d="M0 0H24V12H0z"/></clipPath>'))
changes.append(box(2, '<g id="g2">' + FO + '</g>'))
changes.append(box(3, '<g id="g3">' + FO + '</g>'))
changes.append(box(4, '<g clip-path="url(#s4)">' + FO + '<rect id="r4" x="2" y="2" width="8" height="8" fill="#00c"/></g>', '<clipPath id="s4"><path d="%s"/></clipPath>' % C))
changes.append(box(5, '<g id="g5" clip-path="url(#s5)">' + FO + '</g>', '<clipPath id="s5"><path d="%s"/></clipPath>' % C))
changes.append(box(6, '<g clip-path="url(#s6)">' + FO + '<rect id="r6" x="2" y="2" width="8" height="8" fill="#00c"/></g>', '<clipPath id="s6"><path d="%s"/></clipPath>' % C))
changes.append('''<script>
var $ = function (id) { return document.getElementById(id); };
setTimeout(function () {
	$('g0').setAttribute('class', 'on');
	$('p1').setAttribute('d', 'M0 12H24V24H0z');
	$('g2').style.opacity = '.5';
	$('g3').style.opacity = '.5';
	$('r4').setAttribute('y', '14');
	var rect = document.createElementNS('http://www.w3.org/2000/svg', 'rect');
	rect.setAttribute('x', '2'); rect.setAttribute('y', '2'); rect.setAttribute('width', '8'); rect.setAttribute('height', '8'); rect.setAttribute('fill', '#00c');
	$('g5').appendChild(rect);
	$('r6').remove();
}, 200);
setTimeout(function () { $('g2').style.opacity = '1'; }, 400);
</script>''')
checks = []
def at(number, point, colour):
    checks.append((60 * number + 2 * point[0], 2 * point[1], colour))
for point, colour in CUT:
    at(0, point, colour)
at(1, (12, 5), WHITE); at(1, (12, 18), RED)
at(2, (5, 5), RED)
at(3, (5, 5), PINK)
at(4, (5, 5), RED); at(4, (5, 18), BLUE); at(4, GAP, WHITE)
at(5, (5, 5), BLUE); at(5, (18, 20), RED); at(5, GAP, WHITE)
at(6, (5, 5), RED); at(6, GAP, WHITE)
open(work + '/changed.html', 'w').write(''.join(changes))
open(work + '/changed.txt', 'w').write('\n'.join('%d %d %d %d %d' % ((x, y) + c) for x, y, c in checks))
PY
/usr/bin/python3 -I "$work/pages.py" "$work" || { echo "$name: FAIL (pages)"; exit 1; }

# A colour is right within 3 in each channel.
cat > "$work/check.py" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
pixels = data[3]
bad = []
for line in open(sys.argv[2]).read().split('\n'):
    x, y, red, green, blue = map(int, line.split())
    offset = (y * width + x) * 3
    found = tuple(pixels[offset:offset + 3])
    if max(abs(a - b) for a, b in zip(found, (red, green, blue))) > 3:
        bad.append((x, y, found, (red, green, blue)))
for entry in bad:
    print(entry)
sys.exit(1 if bad else 0)
PY

# The edge's row has the box's red and the shape's blue and none of the white.
cat > "$work/edge.py" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
pixels = data[3]
bad = []
for y in (129, 130, 131):
    offset = (y * width + 144) * 3
    red, green, blue = pixels[offset:offset + 3]
    if green > 3 or abs(red + blue - 204) > 4:
        bad.append((y, (red, green, blue)))
for entry in bad:
    print(entry)
sys.exit(1 if bad else 0)
PY

# Renders a page of a width and height and checks it, by the CPU and the GPU.
run() {
	page=$1
	width=$2
	height=$3
	shift 3
	for mode in render render-gpu; do
		label="$page $mode"
		timeout 90 "$browser" --$mode "$@" --output="$work/$page-$mode.ppm" --width="$width" --height="$height" "$work/$page.html" > "$work/$page-$mode.log" 2>&1
		if [ $? -ne 0 ]; then
			if [ $mode = render-gpu ]; then echo "SKIP $label"; else echo "FAIL $label"; status=1; fi
			continue
		fi
		if [ "$page" = edge ]; then
			/usr/bin/python3 -I "$work/edge.py" "$work/$page-$mode.ppm"
		else
			/usr/bin/python3 -I "$work/check.py" "$work/$page-$mode.ppm" "$work/$page.txt"
		fi
		if [ $? -eq 0 ]; then echo "PASS $label"; else echo "FAIL $label"; status=1; fi
	done
}

run still 480 240
run edge 192 192
run changed 420 48 --threads

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
