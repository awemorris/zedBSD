#!/bin/sh
# Checks the pattern fills and strokes of an svg on the Linux host: the tile's
# place and units, the content's units, the viewBox, href templates, the
# transform, the content's own style, the tile's edge, patterns that paint
# nothing or fall back, patterns that name each other, text, strokes, <use>,
# masks and clip paths, images, hit testing, odd sizes that must end, and a
# change by script seen in a view, also on threads of the view's own.
# Last line: browser-svg-pattern-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-pattern-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-pattern}
name=browser-svg-pattern-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

/usr/bin/python3 -I - "$work" <<'PY' || exit 1
import sys
work = sys.argv[1]
red, blue, white, teal = (255, 0, 0), (0, 0, 255), (255, 255, 255), (0, 128, 128)
lime, gray, orange, black = (0, 255, 0), (128, 128, 128), (255, 165, 0), (0, 0, 0)
purple, green, pink = (128, 0, 128), (0, 128, 0), (255, 192, 203)
points, shapes = [], []

# A cell of 60 pixels square at (100c + 20, 100r + 20), a whole number of 20
# pixel tiles from the svg's origin, and points from its top left.
def cell(label, column, row, shape, expected):
    x, y = column * 100 + 20, row * 100 + 20
    shapes.append(shape.replace('@', 'x=%d y=%d width=60 height=60' % (x, y)))
    for px, py, colour in expected:
        points.append((label, x + px, y + py, colour))

def rect(fill, extra=''):
    return '<rect @ fill="%s" %s />' % (fill, extra)

defs = ('<defs>'
    '<pattern id=a width=20 height=20 patternUnits=userSpaceOnUse><rect width=10 height=10 fill=red /><rect x=10 y=10 width=10 height=10 fill=blue /></pattern>'
    '<pattern id=b width=.5 height=.5><rect width=10 height=10 fill=green /></pattern>'
    '<pattern id=c width=.5 height=.5 patternContentUnits=objectBoundingBox><circle cx=.25 cy=.25 r=.2 fill=purple /></pattern>'
    '<pattern id=o x=5 y=5 width=20 height=20 patternUnits=userSpaceOnUse><rect width=10 height=10 fill=red /></pattern>'
    '<pattern id=vb width=20 height=20 patternUnits=userSpaceOnUse viewBox="0 0 10 10"><rect width=5 height=5 fill=black /></pattern>'
    '<pattern id=f href="#a" x=10 />'
    '<pattern id=g xlink:href="#a" patternTransform="scale(2)"/>'
    '<pattern id=self width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#self)"/><rect width=5 height=5 fill=red /></pattern>'
    '<pattern id=m1 width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#m2)"/></pattern>'
    '<pattern id=m2 width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#m1)"/><rect width=5 height=5 fill=red /></pattern>'
    '<pattern id=nest width=40 height=40 patternUnits=userSpaceOnUse><rect width=30 height=30 fill="url(#a)"/></pattern>'
    '<pattern id=tiny width=.001 height=.001 patternUnits=userSpaceOnUse><rect width=.0005 height=.001 fill=red /></pattern>'
    '<pattern id=zero width=0 height=10 patternUnits=userSpaceOnUse><rect width=5 height=5 fill=red /></pattern>'
    '<pattern id=neg width=-5 height=20 patternUnits=userSpaceOnUse><rect width=5 height=5 fill=red /></pattern>'
    '<pattern id=ov width=20 height=20 patternUnits=userSpaceOnUse overflow=visible><circle r=8 fill=teal /></pattern>'
    '<pattern id=empty width=20 height=20 patternUnits=userSpaceOnUse></pattern>'
    '<pattern id=huge width=100000 height=100000 patternUnits=userSpaceOnUse><rect width=1000 height=1000 fill=pink /></pattern>'
    '<pattern id=seam x=50 y=530 width=1000 height=1000 patternUnits=userSpaceOnUse><rect width=30 height=30 fill=red /><rect x=970 y=970 width=30 height=30 fill=blue /></pattern>'
    '<pattern id=op width=20 height=20 patternUnits=userSpaceOnUse><rect width=10 height=20 fill=red opacity=.5 /></pattern>'
    '<pattern id=inh width=20 height=20 patternUnits=userSpaceOnUse fill=teal><rect width=10 height=10 /></pattern>'
    '<pattern id=cls class=q width=20 height=20 patternUnits=userSpaceOnUse><rect width=10 height=10 /></pattern>'
    '<pattern id=pct width=50% height=20% patternUnits=userSpaceOnUse><rect width=10% height=5% fill=red /></pattern>'
    '<pattern id=dn width=20 height=20 patternUnits=userSpaceOnUse display=none><rect width=10 height=10 fill=red /></pattern>'
    '<pattern id=rot href="#a" patternTransform="rotate(90)"/>'
    '<pattern id=w width=20 height=20 patternUnits=userSpaceOnUse><rect width=10 height=20 fill=white /></pattern>'
    '<pattern id=all width=20 height=20 patternUnits=userSpaceOnUse><rect id=inner width=20 height=20 fill=red /></pattern>'
    '<pattern id=lay width=20 height=20 patternUnits=userSpaceOnUse><clipPath id=lc><rect width=20 height=20 /></clipPath>'
    '<mask id=lm maskUnits=userSpaceOnUse x=0 y=0 width=20 height=20><rect width=20 height=20 fill=white /></mask>'
    '<g opacity=.5><rect width=10 height=20 fill=red clip-path="url(#lc)" mask="url(#lm)"/><rect width=10 height=20 fill=red clip-path="url(#lc)"/></g></pattern>'
    '<mask id=mp><rect width=600 height=600 fill="url(#w)"/></mask>'
    '<clipPath id=cp><rect x=320 y=420 width=30 height=60 fill="url(#empty)"/></clipPath>'
    '<rect id=sq x=420 y=420 width=60 height=60 />'
    '<style>.q{fill:orange}</style></defs>')

cell('checker', 0, 0, rect('url(#a)'), [(5, 5, red), (15, 15, blue), (15, 5, white), (25, 5, red), (55, 55, blue)])
cell('box-units', 1, 0, rect('url(#b)'), [(5, 5, green), (35, 35, green), (15, 15, white)])
cell('content-box', 2, 0, rect('url(#c)'), [(15, 15, purple), (45, 45, purple), (2, 2, white), (30, 30, white)])
cell('offset', 3, 0, rect('url(#o)'), [(7, 7, red), (2, 2, white), (16, 16, white)])
cell('view-box', 4, 0, rect('url(#vb)'), [(5, 5, black), (15, 5, white), (25, 25, black)])
cell('href', 5, 0, rect('url(#f)'), [(15, 5, red), (5, 5, white), (5, 15, blue)])
# Scaled by 2 the period is 40, and the cell starts half a period in along x.
cell('transform', 0, 1, rect('url(#g)'), [(25, 5, red), (35, 15, red), (5, 25, blue), (5, 5, white)])
cell('itself', 1, 1, rect('url(#self)'), [(2, 2, red), (12, 12, white)])
cell('cycle', 2, 1, rect('url(#m1)'), [(2, 2, red), (12, 12, white)])
cell('nested', 3, 1, rect('url(#nest)'), [(5, 5, red), (15, 15, blue), (35, 35, white)])
cell('tiny', 4, 1, rect('url(#tiny)'), [(5, 5, (255, 128, 128)), (33, 41, (255, 128, 128))])
cell('zero', 5, 1, rect('url(#zero)'), [(5, 5, white)])
cell('tile-clip', 0, 2, rect('url(#ov)'), [(2, 2, teal), (18, 18, white), (10, 10, white)])
cell('empty', 1, 2, rect('url(#empty) lime'), [(5, 5, white)])
cell('huge', 2, 2, rect('url(#huge)'), [(30, 30, pink)])
cell('fill-opacity', 3, 2, rect('url(#op)', 'fill-opacity=.5'), [(5, 5, (255, 191, 191)), (15, 5, white)])
cell('zero-fallback', 4, 2, rect('url(#zero) lime'), [(5, 5, lime)])
cell('none-fallback', 5, 2, rect('url(#nothing) lime'), [(5, 5, lime)])
cell('inherit', 0, 3, '<g fill=lime>' + rect('url(#inh)') + '</g>', [(5, 5, teal), (15, 15, white)])
cell('class', 1, 3, rect('url(#cls)'), [(5, 5, orange), (15, 15, white)])
cell('display-none', 2, 3, rect('url(#dn) lime'), [(5, 5, white)])
# Percentages of the 600 by 580 viewport: a period of 300 by 116 with 60 by 29 red.
cell('percent', 3, 3, rect('url(#pct)'), [(5, 35, red), (45, 35, white), (5, 5, white)])
cell('negative', 4, 3, rect('url(#neg) gray'), [(5, 5, gray)])
# A stroke: the tile's teal corner where the line runs.
shapes.append('<line x1=520 x2=580 y1=350 y2=350 stroke="url(#inh)" stroke-width=20 />')
points.extend([('stroke', 525, 345, teal), ('stroke', 535, 345, white), ('stroke', 525, 355, white), ('stroke', 565, 345, teal)])
cell('rotate', 0, 4, rect('url(#rot)'), [(15, 5, red), (5, 5, white), (5, 15, blue)])
# A layer in the tile, then a layer of the picture itself (their sizes differ).
cell('layers', 1, 4, rect('url(#lay)'), [(5, 5, (255, 128, 128)), (15, 5, white)])
shapes.append('<g opacity=.5><rect x=220 y=420 width=60 height=60 fill=blue /><rect x=220 y=420 width=60 height=60 fill=blue /></g>')
points.append(('layer-after', 250, 450, (128, 128, 255)))
cell('clip', 3, 4, rect('red', 'clip-path="url(#cp)"'), [(5, 5, red), (45, 5, white)])
shapes.append('<use href="#sq" fill="url(#a)"/>')
points.extend([('use', 425, 425, red), ('use', 435, 435, blue), ('use', 435, 425, white)])
cell('mask', 5, 4, rect('red', 'mask="url(#mp)"'), [(5, 5, red), (15, 5, white)])
# A seam of a huge tile inside a shape: the last tile's blue corner and the next one's red.
shapes.append('<rect x=20 y=500 width=60 height=60 fill="url(#seam)"/>')
points.extend([('seam', 35, 515, blue), ('seam', 65, 545, red), ('seam', 65, 515, white), ('seam', 35, 545, white)])

open(work + '/page.html', 'w').write('<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;background:#fff}svg{display:block}</style>'
    '<svg width=600 height=580 xmlns:xlink="http://www.w3.org/1999/xlink">' + defs + ''.join(shapes) + '</svg>')
open(work + '/points.txt', 'w').write(''.join('%s %d %d %d %d %d\n' % ((label, x, y) + colour) for label, x, y, colour in points))

# Text filled with a pattern of red alone: red pixels, and no other colour.
open(work + '/text.html', 'w').write('<!DOCTYPE html><style>body{margin:0;background:#fff}svg{display:block}</style>'
    '<svg width=200 height=100><pattern id=r width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill=red /></pattern>'
    '<text x=10 y=80 font-size=80 fill="url(#r)">MW</text></svg>')

# An image (no page engine): its own patterns.
open(work + '/image.svg', 'w').write('<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60">'
    '<pattern id="a" width="20" height="20" patternUnits="userSpaceOnUse" fill="teal"><rect width="10" height="10"/></pattern>'
    '<pattern id="d" width="20" height="20" patternUnits="userSpaceOnUse" style="display:none"><rect width="10" height="10"/></pattern>'
    '<rect width="60" height="30" fill="url(#a)"/><rect y="30" width="60" height="30" fill="url(#d) red"/></svg>')
open(work + '/image.html', 'w').write('<!DOCTYPE html><style>body{margin:0;background:#fff}img{display:block}</style><img src=image.svg>')

# A hit test sees the shape, not the pattern's content, also over a part the pattern leaves empty.
open(work + '/hit.html', 'w').write('<!DOCTYPE html><style>body{margin:0}svg{display:block}</style>'
    '<svg width=100 height=100><pattern id=a width=20 height=20 patternUnits=userSpaceOnUse><rect id=inner width=10 height=10 fill=red /></pattern>'
    '<rect id=shape width=80 height=80 fill="url(#a)"/></svg>'
    '<script>console.log(document.elementFromPoint(5, 5).id); console.log(document.elementFromPoint(15, 15).id);</script>')

# Cycles of hrefs and of content, deep nesting with many shapes, and odd sizes: each must end.
odd = ['<pattern id=c1 width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#c2)"/></pattern>',
    '<pattern id=c2 width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#c3)"/></pattern>',
    '<pattern id=c3 width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#c1)"/></pattern>',
    '<pattern id=h1 href="#h2"/><pattern id=h2 href="#h1" width=20 height=20 patternUnits=userSpaceOnUse />',
    '<pattern id=base width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill="url(#child)"/></pattern><pattern id=child href="#base"/>',
    '<mask id=mm><rect width=100 height=100 fill="url(#pm)"/></mask>',
    '<pattern id=pm width=20 height=20 patternUnits=userSpaceOnUse><rect width=20 height=20 fill=red mask="url(#mm)"/></pattern>']
for level in range(20):
    odd.append('<pattern id=d%d width=%d height=20 patternUnits=userSpaceOnUse>' % (level, 20 + level % 3)
        + '<rect width=20 height=20 fill="url(#d%d)" stroke="url(#d%d)"/>' % (level + 1, level + 1) * 8 + '</pattern>')
sizes = [('1e-6', ''), ('1e30', ''), ('NaN', ''), ('20', 'patternTransform="scale(0)"'), ('20', 'patternTransform="scale(1e-9)"'),
    ('20', 'patternTransform="scale(1e9)"'), ('20', 'patternTransform="translate(1e30,0)"'), ('1e-30', 'patternTransform="scale(1e30)"'),
    ('20', 'viewBox="0 0 1e-30 1e-30"'), ('20', 'patternTransform="skewX(89.9999)"'), ('1e9', 'patternTransform="rotate(45)"')]
for index, (size, extra) in enumerate(sizes):
    odd.append('<pattern id=s%d width=%s height=%s patternUnits=userSpaceOnUse %s><rect width=10 height=10 fill=red /></pattern>' % (index, size, size, extra))
names = ['c1', 'h1', 'base', 'child', 'mm', 'pm'] + ['s%d' % index for index in range(len(sizes))]
body = ''.join('<rect x=%d y=%d width=30 height=30 fill="url(#%s)"/>' % (index % 10 * 40, index // 10 * 40, name) for index, name in enumerate(names))
# The deep nest last: it may use up the elements the picture visits.
open(work + '/odd.html', 'w').write('<!DOCTYPE html><style>body{margin:0;background:#fff}svg{display:block}</style>'
    '<svg width=400 height=400>' + ''.join(odd) + body + '<rect x=360 y=360 width=30 height=30 fill=blue /><rect y=300 width=30 height=30 fill="url(#d0)"/></svg>')

# Changes by script seen in a view: the content's class and attribute, in the same svg and in another one.
def view(page, body, draws):
    open(work + '/view-' + page + '.html', 'w').write('<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;background:#fff}svg{display:block}.o .k{fill:#f00}.k{fill:#00f}</style>' + body)
    times = []
    for index, (time, colour) in enumerate(draws):
        picture = 'view-%s-%d' % (page, index)
        open(work + '/' + picture + '.txt', 'w').write('%s 5 5 %d %d %d\n' % ((picture,) + colour))
        times.append('%d %s\n' % (time, picture))
    open(work + '/view-' + page + '.times', 'w').write(''.join(times))

pattern = '<pattern id=p width=20 height=20 patternUnits=userSpaceOnUse><rect class=k id=c width=10 height=10 /></pattern>'
shape = '<rect width=80 height=80 fill="url(#p)"/>'
change = lambda code: '<script>setTimeout(function () { %s }, 800);</script>' % code
view('class', '<svg width=80 height=80 id=s>' + pattern + shape + '</svg>' + change('document.getElementById("s").setAttribute("class", "o");'),
     [(300, blue), (1600, red)])
view('attribute', '<svg width=80 height=80>' + pattern.replace('class=k ', 'fill=blue ') + shape + '</svg>'
     + change('document.getElementById("c").setAttribute("fill", "red");'), [(300, blue), (1600, red)])
view('other', '<svg width=80 height=80>' + shape + '</svg><svg width=0 height=0>' + pattern.replace('class=k ', 'fill=blue ') + '</svg>'
     + change('document.getElementById("c").setAttribute("fill", "red");'), [(300, blue), (1600, red)])
PY

# Checks the points of a picture: $1 PPM, $2 points, $3 width, $4 height, $5 label.
points() {
	if /usr/bin/python3 -I - "$1" "$2" $3 $4 <<'PY'
import sys
width, height = int(sys.argv[3]), int(sys.argv[4])
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - width * height * 3:]
bad = []
for line in open(sys.argv[2]).read().splitlines():
    label, x, y, red, green, blue = line.split()
    x, y = int(x), int(y)
    found = tuple(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3])
    if max(abs(a - b) for a, b in zip(found, (int(red), int(green), int(blue)))) > 3:
        bad.append((label, x, y, found))
for entry in bad:
    print(entry)
sys.exit(1 if bad else 0)
PY
	then echo "PASS $5"; else echo "FAIL $5"; status=1; fi
}

# Draws a page within $limit seconds: $1 page, $2 render or render-gpu, $3 width, $4 height; 1 when it fails (a
# missing GPU is skipped).
limit=20
draw() {
	timeout $limit "$browser" --$2 --output="$work/$1-$2.ppm" --width=$3 --height=$4 "$work/$1.html" > "$work/$1-$2.log" 2>&1
	result=$?
	[ $result -eq 0 ] && return 0
	if [ $2 = render-gpu ] && [ $result -ne 124 ]; then echo "SKIP $1 $2"; else echo "FAIL $1 $2 ($result)"; status=1; fi
	return 1
}

for mode in render render-gpu; do
	draw page $mode 600 580 && points "$work/page-$mode.ppm" "$work/points.txt" 600 580 "page $mode"
	draw image $mode 100 100 || continue
	printf 'image 5 5 0 128 128\nimage 15 5 255 255 255\nimage 5 35 255 255 255\n' > "$work/image.txt"
	points "$work/image-$mode.ppm" "$work/image.txt" 100 100 "image $mode"
done
for mode in render render-gpu; do
	draw text $mode 200 100 || continue
	if /usr/bin/python3 -I - "$work/text-$mode.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 200 * 100 * 3:]
reds, others = 0, 0
for offset in range(0, len(pixels), 3):
    red, green, blue = pixels[offset:offset + 3]
    if red == 255 and green < 128 and blue < 128:
        reds += 1
    if red < 250 or abs(green - blue) > 3:
        others += 1
print(reds, others)
sys.exit(0 if reds > 500 and others == 0 else 1)
PY
	then echo "PASS text $mode"; else echo "FAIL text $mode"; status=1; fi
done

# The odd page ends (its deep nest takes much longer under a sanitizer), and what follows the patterns in it is drawn.
printf 'odd 375 375 0 0 255\n' > "$work/odd.txt"
limit=90
for mode in render render-gpu; do
	draw odd $mode 400 400 && points "$work/odd-$mode.ppm" "$work/odd.txt" 400 400 "odd $mode"
done

timeout 20 "$browser" --run "$work/hit.html" > "$work/hit.log" 2>&1
if [ "$(cat "$work/hit.log")" = "$(printf 'shape\nshape')" ]; then echo "PASS hit"; else echo "FAIL hit"; status=1; fi

# The pages of the view, drawn at their times, on the caller's thread and on the view's own.
lib=$(cd "$(dirname -- "$browser")/../lib" && pwd) || exit 1
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. \
    tests/browser-mask-element-host-test.c userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -l:libvulkan.so.1 -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/view" > "$work/view-build.log" 2>&1 ||
	{ echo "$name: FAIL (view build)"; exit 1; }
for page in class attribute other; do
	for threads in "" own; do
		dir="$work/view-$page$threads"
		mkdir -p "$dir" || exit 1
		XDG_DATA_HOME="$work/data" timeout 60 "$work/view" "$work/view-$page.html" "$work/view-$page.times" "$dir" $threads > "$dir/log" 2>&1
		if [ $? -ne 0 ]; then
			echo "FAIL view $page $threads"; status=1
			continue
		fi
		while read -r time picture; do
			points "$dir/$picture.ppm" "$work/$picture.txt" 100 100 "$picture $threads"
		done < "$work/view-$page.times"
	done
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
