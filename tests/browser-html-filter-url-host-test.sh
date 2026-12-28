#!/bin/sh
# Checks filter: url(#id) of HTML boxes on the Linux host, on the CPU and the
# GPU renderer: the reference box (descendants, shadows, overflow, hidden and
# clear boxes), the default and the userSpaceOnUse region, zoom and transform
# scales, opacity on the box and around it, the cases that leave the box plain,
# lists of functions and urls, the color spaces, a replaced box, a frame, a
# nested filter, a repeated drawing, a view transition's old image, two boxes of
# one filter at different places, a huge scale, the CPU's budget of a frame
# (the same at every frame and scroll), a shadow that reaches past its region and
# the pipelines made only when a program needs them, a screen of shadowed boxes,
# the passes that share pictures and boxes filled over several frames.  The
# GPU renderer draws the filters itself (no group drawn apart), and every
# primitive looks as the CPU renderer draws it (a few pixels may differ by
# the eight bits of the pictures between the GPU's passes).
# The expected places and colors follow Filter Effects 1 as Chromium draws it.
# Last line: browser-html-filter-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-html-filter-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-html-filter.XXXXXX")}
name=browser-html-filter-url-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  .b { position: absolute; width: 60px; height: 40px; background: #e00; }
  .c { position: absolute; left: 30px; top: 20px; width: 60px; height: 60px; background: #0a0; }
  #lime { flood-color: #0f0; }
</style>
<body>
<svg width="0" height="0" style="position:absolute">
  <filter id="flood"><feFlood flood-color="#00f"/></filter>
  <filter id="user" filterUnits="userSpaceOnUse" x="10" y="5" width="20" height="20"><feFlood flood-color="#00f"/></filter>
  <filter id="empty"></filter>
  <filter id="narrow" width="0"><feFlood flood-color="#00f"/></filter>
  <filter id="hidden" style="display:none"><feFlood flood-color="#00f"/></filter>
  <filter id="grays" color-interpolation-filters="sRGB"><feColorMatrix type="saturate" values="0"/></filter>
  <filter id="grayl"><feColorMatrix type="saturate" values="0"/></filter>
  <filter id="far"><feOffset dx="100000" dy="0"/></filter>
  <filter id="move"><feOffset dx="30" dy="0"/></filter>
  <filter id="lime"><feFlood/></filter>
  <filter id="sheet"><feFlood id="lime-flood" style="flood-color:#0f0"/></filter>
</svg>
<svg style="display:none"><filter id="gone"><feFlood flood-color="#00f"/></filter></svg>

<!-- the reference box -->
<div class="b" style="left:20px;top:20px;filter:url(#flood)"></div>
<div class="b" style="left:120px;top:20px;filter:url(#flood)"><div class="c"></div></div>
<div class="b" style="left:240px;top:20px;filter:url(#flood);overflow:hidden"><div class="c"></div></div>
<div class="b" style="left:340px;top:20px;filter:url(#flood)"><div class="c" style="visibility:hidden"></div></div>
<div class="b" style="left:440px;top:20px;filter:url(#flood)"><div class="c" style="opacity:0"></div></div>
<div class="b" style="left:580px;top:40px;filter:url(#flood);box-shadow:0 0 0 20px #0f0"></div>

<!-- userSpaceOnUse from the border box, zoom; the cases that leave the box plain -->
<div class="b" style="left:20px;top:140px;filter:url(#user);border:10px solid #0a0;padding:5px"></div>
<div class="b" style="left:60px;top:70px;zoom:2;filter:url(#user)"></div>
<div class="b" style="left:220px;top:140px;filter:url(#empty)"></div>
<div class="b" style="left:300px;top:140px;filter:url(#nothing)"></div>
<div class="b" style="left:380px;top:140px;filter:url(#narrow)"></div>
<div class="b" style="left:460px;top:140px;filter:url(#hidden)"></div>
<div class="b" style="left:540px;top:140px;filter:url(#nothing) blur(2px)"></div>
<div class="b" style="left:620px;top:140px;filter:blur(2px)"></div>
<div class="b" style="left:700px;top:140px;filter:url(#gone)"></div>

<!-- color spaces, the list's order, scales, opacity, a far offset -->
<div class="b" style="left:20px;top:220px;filter:url(#grayl)"></div>
<div class="b" style="left:100px;top:220px;filter:url(#grays) blur(2px)"></div>
<div style="position:absolute;left:180px;top:220px;width:0;height:40px;filter:url(#flood)"></div>
<div class="b" style="left:260px;top:220px;filter:url(#flood);transform:scale(1.5)"></div>
<div class="b" style="left:400px;top:220px;filter:url(#user);transform:scale(2,1.5)"></div>
<div class="b" style="left:520px;top:220px;filter:url(#flood);opacity:.5"></div>
<div style="position:absolute;left:620px;top:220px;opacity:.5"><div class="b" style="filter:url(#flood)"></div></div>
<div class="b" style="left:720px;top:220px;filter:url(#far)"></div>

<!-- turned, a frame, a sheet's flood color, a move, a nested filter, in-flow opacity, a replaced box -->
<div class="b" style="left:20px;top:320px;filter:url(#flood);transform:rotate(30deg)"></div>
<iframe style="position:absolute;left:100px;top:320px;width:100px;height:80px;border:0" srcdoc="<style>body{margin:0;background:#fff}</style><svg width=0 height=0 style='position:absolute'><filter id=f><feFlood flood-color=#00f /></filter></svg><div style='position:absolute;left:10px;top:10px;width:60px;height:40px;background:#e00;filter:url(#f)'></div>"></iframe>
<div class="b" style="left:220px;top:320px;filter:url(#sheet)"></div>
<div class="b" style="left:300px;top:320px;filter:url(#move)"></div>
<div class="b" style="left:400px;top:320px;filter:url(#grays)"><div style="width:20px;height:20px;background:#000;filter:url(#flood)"></div></div>
<div style="position:absolute;left:520px;top:320px;width:60px"><div style="width:60px;height:40px;background:#e00;opacity:.5;filter:url(#flood)"></div></div>
<div style="position:absolute;left:620px;top:320px;line-height:0;font-size:0"><canvas width="40" height="30" style="filter:url(#flood)"></canvas></div>
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys
from PIL import Image

image = Image.open(sys.argv[1]).convert('RGB')
white = (255, 255, 255)
blue = (0, 0, 255)
red = (238, 0, 0)
half = (127, 127, 255)
failed = []


def near(point, color, slack=3):
    got = image.getpixel(point)
    return all(abs(a - b) <= slack for a, b in zip(got, color))


def want(label, color, *points):
    for point in points:
        if not near(point, color):
            failed.append('%s %r is %r, not %r' % (label, point, image.getpixel(point), color))


want('flood', blue, (15, 17), (84, 62))
want('flood-outside', white, (12, 17), (88, 62), (15, 67))
want('union', blue, (112, 13), (217, 106))
want('union-outside', white, (109, 13), (221, 106))
want('overflow', blue, (235, 17), (304, 62))
want('overflow-outside', white, (310, 70), (308, 17))
want('hidden', blue, (335, 17), (404, 62))
want('hidden-outside', white, (408, 70))
want('clear', blue, (432, 13), (537, 106))
want('shadow', blue, (551, 13), (668, 106))
want('shadow-outside', white, (548, 13), (672, 106))

want('user', blue, (31, 146), (48, 163))
want('user-outside', white, (28, 146), (52, 146), (21, 141), (31, 168))
want('zoom', blue, (141, 151), (178, 188))
want('zoom-outside', white, (138, 151), (182, 151), (121, 141))
want('empty', red, (222, 142), (278, 178))
want('empty-outside', white, (218, 142))
want('missing', red, (302, 142), (358, 178))
want('narrow', red, (382, 142), (438, 178))
want('display-none', red, (462, 142), (518, 178))
want('display-none-svg', red, (702, 142), (758, 178))
for x in range(-8, 68):
    for y in (142, 160):
        if not near((540 + x, y), image.getpixel((620 + x, y)), 1):
            failed.append('missing-then-blur column %d differs from blur(2px)' % x)
            break

want('linear', (118, 118, 118), (50, 240))
want('srgb', (51, 51, 51), (130, 240))
# A blur's edge is symmetric: the pixels on each side of it make the box's gray and white together.
edge = [image.getpixel((x, 240))[0] for x in (99, 100)]
if abs(sum(edge) - (51 + 255)) > 6:
    failed.append('srgb-blurred edge %r' % (edge,))
want('zero-width', white, (178, 218), (182, 240))
want('scale', blue, (238, 206), (342, 274))
want('scale-outside', white, (233, 206), (348, 274))
want('scale-both', blue, (392, 220), (428, 245))
want('scale-both-outside', white, (387, 230), (433, 230), (400, 252), (401, 214))
want('opacity', half, (516, 218), (548, 240))
want('opacity-around', half, (616, 218), (648, 240))
want('far', white, (722, 240), (778, 240), (750, 222))

want('turned', blue, (50, 340))
want('turned-outside', white, (15, 317), (85, 363))
want('frame', blue, (105, 327), (174, 372))
want('frame-outside', white, (102, 327))
want('sheet', (0, 255, 0), (222, 322), (278, 358))
want('move', red, (332, 340), (364, 340))
want('move-outside', white, (328, 340), (368, 340), (302, 340))
want('nested-inner', (18, 18, 18), (405, 325))
want('nested-outer', (51, 51, 51), (440, 350))
want('in-flow-opacity', half, (516, 318), (548, 340))
want('replaced', blue, (617, 318), (640, 335), (662, 351))

for line in failed:
    print(line)
print('checked %s: %d wrong' % (sys.argv[1].rsplit('/', 1)[-1], len(failed)))
sys.exit(1 if failed else 0)
PY

# The GPU renderer's runs print their counts: a group it left to the CPU renderer is a failure.
gpu_alone() {
	if grep -q 'gpu\.group\.apart\.count=[1-9]' "$1"; then
		echo "FAIL $2 (a group drawn apart by the CPU renderer)"; status=1
	fi
}

for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --stats --output="$work/$mode.ppm" --width=800 --height=420 "$work/page.html" > "$work/$mode.log" 2>&1; then
		/usr/bin/python3 -I "$work/check.py" "$work/$mode.ppm" || { echo "FAIL $mode"; status=1; }
	else
		echo "FAIL $mode (no picture)"; status=1
	fi
done
gpu_alone "$work/render-gpu.log" page

# The two renderers draw the same picture.
if [ -f "$work/render.ppm" ] && [ -f "$work/render-gpu.ppm" ]; then
	/usr/bin/python3 -I - "$work/render.ppm" "$work/render-gpu.ppm" <<'PY' || { echo "FAIL cpu-gpu"; status=1; }
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert('RGB')
b = Image.open(sys.argv[2]).convert('RGB')
worst = max(high for low, high in ImageChops.difference(a, b).getextrema())
print('cpu and gpu differ by at most %d' % worst)
sys.exit(0 if worst <= 2 else 1)
PY
fi

# Every primitive, operator and mode, on a box of a gradient: both renderers, three pages within a frame's room for passes.
/usr/bin/python3 -I - "$work" <<'PY' || status=1
import sys
work = sys.argv[1]
flood = '<feFlood flood-color="%s" flood-opacity="%s" result="f"/>'
composite = '<feComposite in="%s" in2="%s" operator="%s"/>'
filters = []
for operator in ('over', 'in', 'out', 'atop', 'xor'):
    filters.append((operator, '', flood % ('#3c7', '.6') + composite % ('f', 'SourceGraphic', operator)))
filters.append(('lighter', '', flood % ('#347', '1') + composite % ('SourceGraphic', 'f', 'lighter')))
filters.append(('arithmetic', '', flood % ('#88c', '1') + '<feComposite in="SourceGraphic" in2="f" operator="arithmetic" k1=".5" k2=".3" k3=".2" k4=".1"/>'))
filters.append(('arithmetic-alpha', ' color-interpolation-filters="sRGB"', '<feComposite in="SourceGraphic" in2="SourceAlpha" operator="arithmetic" k2=".8" k4=".2"/>'))
for mode, color in (('multiply', '#8c6'), ('screen', '#835'), ('darken', '#888'), ('lighten', '#888')):
    filters.append((mode, '', flood % (color, '.7') + '<feBlend in="SourceGraphic" in2="f" mode="%s"/>' % mode))
filters.append(('matrix', '', '<feColorMatrix type="matrix" values="0 1 0 0 0.1  0 0 1 0 0  1 0 0 0 0  0 0 0 0.8 0"/>'))
filters.append(('saturate', '', '<feColorMatrix type="saturate" values="0"/>'))
filters.append(('hue', ' color-interpolation-filters="sRGB"', '<feColorMatrix type="hueRotate" values="90"/>'))
filters.append(('luminance', '', '<feColorMatrix type="luminanceToAlpha"/>'))
filters.append(('table', '', '<feComponentTransfer><feFuncR type="table" tableValues="1 0.2 0.6 0"/><feFuncG type="discrete" tableValues="0 .5 1"/><feFuncB type="table" tableValues="0 1"/><feFuncA type="table" tableValues="0 .9"/></feComponentTransfer>'))
filters.append(('gamma', '', '<feComponentTransfer><feFuncR type="gamma" amplitude="1" exponent="2.2" offset="0.05"/><feFuncG type="linear" slope="-1" intercept="1"/><feFuncB type="gamma" amplitude=".8" exponent=".5"/></feComponentTransfer>'))
filters.append(('blur', '', '<feGaussianBlur stdDeviation="3"/>'))
filters.append(('blur-srgb', ' color-interpolation-filters="sRGB"', '<feGaussianBlur stdDeviation="3"/>'))
filters.append(('blur-small', '', '<feGaussianBlur stdDeviation="0.8"/>'))
filters.append(('blur-axes', '', '<feGaussianBlur stdDeviation="6 1"/>'))
filters.append(('blur-wide', ' x="-1" y="-1" width="3" height="3"', '<feGaussianBlur stdDeviation="50"/>'))
filters.append(('offset', '', '<feOffset dx="6.5" dy="-3.25"/>'))
filters.append(('shadow', '', '<feDropShadow dx="7" dy="5" stdDeviation="2" flood-color="#927" flood-opacity=".8"/>'))
filters.append(('shadow-sharp', '', '<feDropShadow dx="-6" dy="4" stdDeviation="0" flood-color="#000"/>'))
filters.append(('merge', '', '<feOffset in="SourceAlpha" dx="5" dy="5" result="o"/><feGaussianBlur in="o" stdDeviation="2" result="s"/><feMerge><feMergeNode in="s"/><feMergeNode in="SourceGraphic"/></feMerge>'))
filters.append(('chain', '', '<feGaussianBlur in="SourceAlpha" stdDeviation="2" result="a"/><feFlood flood-color="#f60" result="f"/><feComposite in="f" in2="a" operator="in" result="g"/><feComposite in="g" in2="SourceAlpha" operator="out"/>'))
filters.append(('region', ' x="25%" y="25%" width="50%" height="50%"', '<feColorMatrix type="saturate" values=".5"/>'))
filters.append(('subregion', '', '<feFlood flood-color="#00f" x="10" y="10" width="20" height="15" result="f"/><feMerge><feMergeNode in="SourceGraphic"/><feMergeNode in="f"/></feMerge>'))
boxes = ['filter:url(#%s)' % name for name, attributes, inside in filters]
boxes.append('filter:blur(2px) url(#matrix) invert(1) url(#offset) sepia(1)')
boxes.append('filter:url(#shadow) hue-rotate(90deg);opacity:.7')
boxes.append('transform:rotate(20deg);filter:url(#merge)')
boxes.append('transform:scale(1.5);filter:url(#blur)')
head = ('<!DOCTYPE html>\n<meta charset="utf-8">\n<style>body { margin: 0; background: #fff; } '
        '.b { position: absolute; width: 70px; height: 46px; border: 4px solid #248; border-radius: 9px; '
        'background: linear-gradient(90deg, #e00, #0a0, #00c, rgba(255,200,0,.5)); }</style>\n'
        '<svg width="0" height="0" style="position:absolute">%s</svg>\n') % ''.join(
        '<filter id="%s"%s>%s</filter>' % f for f in filters)
for page in range(3):
    body = ''
    for place, style in enumerate(boxes[page * 12:(page + 1) * 12]):
        body += '<div class="b" style="left:%dpx;top:%dpx;%s"></div>\n' % (40 + (place % 6) * 120, 40 + (place // 6) * 130, style)
    open('%s/every%d.html' % (work, page), 'w').write(head + body)
PY
for page in 0 1 2; do
	for mode in render render-gpu; do
		timeout 90 "$browser" --$mode --stats --output="$work/every$page-$mode.ppm" --width=800 --height=300 "$work/every$page.html" > "$work/every$page-$mode.log" 2>&1 ||
			{ echo "FAIL every$page $mode (no picture)"; status=1; }
	done
	gpu_alone "$work/every$page-render-gpu.log" "every$page"
	/usr/bin/python3 -I - "$work/every$page-render.ppm" "$work/every$page-render-gpu.ppm" <<'PY' || { echo "FAIL every$page cpu-gpu"; status=1; }
import sys
from PIL import Image, ImageChops
difference = ImageChops.difference(Image.open(sys.argv[1]).convert('RGB'), Image.open(sys.argv[2]).convert('RGB'))
worst = max(high for low, high in difference.getextrema())
apart = sum(1 for pixel in difference.getdata() if max(pixel) > 2)
print('every primitive: cpu and gpu differ by at most %d, %d pixels by more than 2' % (worst, apart))
sys.exit(0 if worst <= 3 and apart <= 100 else 1)
PY
done

# A frame scaled by its box scales the filter program painted into it.
cat > "$work/scaled.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>body { margin: 0; background: #fff; }</style>
<iframe style="position:absolute;left:100px;top:100px;width:100px;height:80px;border:0;transform:scale(2,1.5)" srcdoc="<style>body{margin:0;background:#fff}</style><svg width=0 height=0 style='position:absolute'><filter id=u filterUnits='userSpaceOnUse' x='10' y='5' width='20' height='20'><feFlood flood-color=#00f /></filter></svg><div style='position:absolute;left:10px;top:10px;width:60px;height:40px;background:#e00;filter:url(#u)'></div>"></iframe>
HTML
for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --stats --output="$work/scaled-$mode.ppm" --width=300 --height=250 "$work/scaled.html" > "$work/scaled-$mode.log" 2>&1; then
		/usr/bin/python3 -I - "$work/scaled-$mode.ppm" <<'PY' || { echo "FAIL scaled $mode"; status=1; }
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
# The frame's box (10, 10) 60x40 at twice and one and a half its size about (150, 140): the region x 10..30, y 5..25 of the box.
blue = [(91, 104), (128, 131)]
white = [(87, 110), (132, 110), (100, 100), (100, 136), (150, 140)]
ok = all(image.getpixel(p) == (0, 0, 255) for p in blue) and all(image.getpixel(p) == (255, 255, 255) for p in white)
sys.exit(0 if ok else 1)
PY
	else
		echo "FAIL scaled $mode (no picture)"; status=1
	fi
done
gpu_alone "$work/scaled-render-gpu.log" scaled

# A turning box inside a filtered one is drawn again at each frame.
cat > "$work/turning.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  .b { position: absolute; left: 20px; top: 20px; width: 60px; height: 40px; background: #e00; filter: url(#move); }
  .t { width: 10px; height: 10px; background: #000; animation: turn 1s linear infinite; }
  @keyframes turn { from { transform: rotate(0deg); } to { transform: rotate(360deg); } }
</style>
<svg width="0" height="0" style="position:absolute"><filter id="move"><feOffset dx="30" dy="0"/></filter></svg>
<div class="b"><div class="t"></div></div>
HTML
for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --stats --render-frames=8 --output="$work/turning-$mode.ppm" --width=200 --height=100 "$work/turning.html" > "$work/turning-$mode.log" 2>&1; then
		/usr/bin/python3 -I - "$work/turning-$mode.ppm" <<'PY' || { echo "FAIL turning $mode"; status=1; }
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
ok = image.getpixel((75, 45)) == (238, 0, 0) and image.getpixel((30, 45)) == (255, 255, 255)
sys.exit(0 if ok else 1)
PY
	else
		echo "FAIL turning $mode (no picture)"; status=1
	fi
done
gpu_alone "$work/turning-render-gpu.log" turning

# A view transition's old image is the box as it was, filtered.
cat > "$work/transition.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  .b { position: absolute; left: 20px; top: 20px; width: 60px; height: 40px; background: #e00; filter: url(#flood); }
  ::view-transition-old(root) { animation: none; opacity: 1; }
  ::view-transition-new(root) { animation: none; opacity: 0; }
  ::view-transition-group(root) { animation-duration: 100s; }
</style>
<svg width="0" height="0" style="position:absolute"><filter id="flood"><feFlood flood-color="#00f"/></filter></svg>
<div class="b"></div>
<script>
document.startViewTransition(function () {
  var box = document.querySelector('.b');
  box.style.filter = 'none';
  box.style.background = '#0a0';
});
</script>
HTML
for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --stats --settle-ms=1000 --output="$work/transition-$mode.ppm" --width=200 --height=100 "$work/transition.html" > "$work/transition-$mode.log" 2>&1; then
		/usr/bin/python3 -I - "$work/transition-$mode.ppm" <<'PY' || { echo "FAIL transition $mode"; status=1; }
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
ok = image.getpixel((15, 17)) == (0, 0, 255) and image.getpixel((50, 40)) == (0, 0, 255)
sys.exit(0 if ok else 1)
PY
	else
		echo "FAIL transition $mode (no picture)"; status=1
	fi
done
gpu_alone "$work/transition-render-gpu.log" transition

# Two boxes of one filter of the same geometry at different places of the page draw their own parts of it, at
# every frame (a kept picture of one is not the other's).
cat > "$work/two.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>body { margin: 0; background: #fff; height: 8000px; overflow: hidden; }</style>
<svg width="0" height="0" style="position:absolute">
<filter id="bands" filterUnits="userSpaceOnUse" x="0" y="0" width="100" height="8000">
<feFlood flood-color="#f00" x="0" y="0" width="100" height="8000" result="a"/>
<feFlood flood-color="#00f" x="0" y="1300" width="100" height="100" result="b"/>
<feMerge><feMergeNode in="a"/><feMergeNode in="b"/></feMerge></filter></svg>
<div style="position:absolute;left:0;top:-1200px;width:100px;height:8000px;filter:url(#bands)"></div>
<div style="position:absolute;left:150px;top:-1000px;width:100px;height:8000px;filter:url(#bands)"></div>
HTML
for frames in 1 3; do
	for mode in render render-gpu; do
		if timeout 90 "$browser" --$mode --stats --render-frames=$frames --output="$work/two-$mode-$frames.ppm" --width=300 --height=420 "$work/two.html" > "$work/two-$mode-$frames.log" 2>&1; then
			/usr/bin/python3 -I - "$work/two-$mode-$frames.ppm" <<'PY' || { echo "FAIL two $mode $frames"; status=1; }
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
red, blue = (255, 0, 0), (0, 0, 255)
# The blue band is at 1300..1400 of each box: 100..200 of the first (top -1200), 300..400 of the second (top -1000).
ok = (image.getpixel((20, 150)) == blue and image.getpixel((20, 350)) == red and
      image.getpixel((170, 150)) == red and image.getpixel((170, 350)) == blue)
sys.exit(0 if ok else 1)
PY
		else
			echo "FAIL two $mode $frames (no picture)"; status=1
		fi
	done
done
gpu_alone "$work/two-render-gpu-3.log" two

# A filter's reach under an ancestor's huge scale stays in bounds (the page only has to be drawn).
cat > "$work/grow.html" <<'HTML'
<!doctype html><body style="margin:0"><svg width=0 height=0><filter id=f x="-10" y="-10" width="21" height="21"><feOffset dx="3000" dy="0"/><feGaussianBlur stdDeviation="90"/></filter></svg>
<div style="transform:scale(100000000);transform-origin:0 0;width:100px;height:100px"><div style="filter:url(#f);width:50px;height:50px;background:red"></div></div>
HTML
for mode in render render-gpu; do
	timeout 90 "$browser" --$mode --output="$work/grow-$mode.ppm" --width=300 --height=200 "$work/grow.html" > "$work/grow-$mode.log" 2>&1 ||
		{ echo "FAIL grow $mode (no picture)"; status=1; }
done

# Past the frame's budget of pixels for url() programs on the CPU, boxes are drawn without their filters, the same
# at every frame.  By hand: a box's program weighs 10 (one gamma transfer) on 600 columns, so a band of scroll
# positions takes 2^25 / 6000 = 5592 rows; the window is 400 high and the bands 50.  The fullest, rows 50..500,
# holds 5310 after the first 14 boxes; of the later ones only box 19 (top 228, 272 rows there) is the first to fit.
/usr/bin/python3 -I - "$work" <<'PY'
import sys
page = ('<!DOCTYPE html>\n<meta charset="utf-8">\n<style>body { margin: 0; background: #fff; overflow: hidden; } '
        '.f { position: absolute; left: 0; width: 600px; height: 400px; background: #888; filter: url(#g); }</style>\n'
        '<svg width="0" height="0" style="position:absolute"><filter id="g" x="0" y="0" width="1" height="1" color-interpolation-filters="sRGB">'
        '<feComponentTransfer><feFuncR type="gamma" exponent="2.2"/><feFuncG type="gamma" exponent="1.7"/><feFuncB type="gamma" exponent="1.3"/></feComponentTransfer></filter></svg>\n')
page += ''.join('<div class="f" style="top:%dpx"></div>\n' % (index * 12) for index in range(24))
open(sys.argv[1] + '/budget.html', 'w').write(page)
PY
for frames in 1 3; do
	if ! timeout 120 "$browser" --render --render-frames=$frames --output="$work/budget-$frames.ppm" --width=600 --height=400 "$work/budget.html" > "$work/budget-$frames.log" 2>&1; then
		echo "FAIL budget $frames (no picture)"; status=1
	fi
done
/usr/bin/python3 -I - "$work/budget-1.ppm" "$work/budget-3.ppm" <<'PY' || { echo "FAIL budget"; status=1; }
import sys
from PIL import Image, ImageChops
a = Image.open(sys.argv[1]).convert('RGB')
b = Image.open(sys.argv[2]).convert('RGB')
# Each box shows a 12 pixel strip: filtered (#888 through the gammas) or plain #888.
strips = [a.getpixel((100, index * 12 + 4)) for index in range(24)]
shown = ''.join('-' if pixel == (136, 136, 136) else '#' for pixel in strips)
print('budget strips %s' % shown)
ok = shown == '##############-----#----'
ok = ok and ImageChops.difference(a, b).getbbox() is None
sys.exit(0 if ok else 1)
PY

# Which boxes get their url() programs does not change with a scroll, of the page or of a scroller: 24 cards with a
# shadow (and a fixed box with one), at scroll 0 to 1200, on the CPU and on the GPU without its blur (as on V3D).
# Every card in the window shows its shadow or lacks it at every place; the first has it and some lack it.
/usr/bin/python3 -I - "$work" <<'PY'
import sys
work = sys.argv[1]
head = ('<!DOCTYPE html>\n<meta charset="utf-8">\n<style>body { margin: 0; background: #fff; } '
        '.b { float: left; margin: 20px; width: 600px; height: 420px; filter: url(#f); background: #fff; '
        'border: 1px solid #ccc; box-sizing: border-box; } .s { height: 1000px; overflow: auto; } '
        '.p { position: fixed; left: 625px; top: 500px; width: 30px; height: 60px; background: #fff; filter: url(#f); }</style>\n'
        '<svg width="0" height="0" style="position:absolute"><filter id="f"><feGaussianBlur in="SourceAlpha" stdDeviation="6"/>'
        '<feOffset dx="0" dy="6" result="o"/><feComponentTransfer><feFuncA type="linear" slope=".5"/></feComponentTransfer>'
        '<feMerge><feMergeNode/><feMergeNode in="SourceGraphic"/></feMerge></filter></svg>\n')
cards = ''.join('<div class="b">%d</div>\n' % i for i in range(24))
for offset in range(0, 1300, 100):
    for kind, body in (('root', cards + '<script>scrollTo(0, %d)</script>\n' % offset),
                       ('in', '<div class="s" id="s">' + cards + '</div><script>s.scrollTop = %d</script>\n' % offset)):
        for pinned in ('', 'pin'):
            extra = '<div class="p"></div>\n' if pinned else ''
            open('%s/shadow-%s%s-%d.html' % (work, kind, pinned, offset), 'w').write(head + extra + body)
PY
for kind in root in rootpin inpin; do
	for mode in cpu gpu; do
		for offset in 0 100 200 300 400 500 600 700 800 900 1000 1100 1200; do
			page=shadow-$kind-$offset
			if [ $mode = cpu ]; then
				timeout 120 "$browser" --render --output="$work/$page-$mode.ppm" --width=1920 --height=1080 "$work/$page.html" > "$work/$page-$mode.log" 2>&1
			else
				BROWSER_GPU_DRAW=noblur timeout 120 "$browser" --render-gpu --output="$work/$page-$mode.ppm" --width=1920 --height=1080 "$work/$page.html" > "$work/$page-$mode.log" 2>&1
			fi || { echo "FAIL $page $mode (no picture)"; status=1; }
		done
		/usr/bin/python3 -I - "$work" $kind $mode <<'PY' || { echo "FAIL scroll $kind $mode"; status=1; }
import sys
from PIL import Image
work, kind, mode = sys.argv[1:4]
view = 1000 if kind.startswith('in') else 1080
seen = {}
pinned = set()
wrong = 0
for offset in range(0, 1300, 100):
    image = Image.open('%s/shadow-%s-%d-%s.ppm' % (work, kind, offset, mode)).convert('RGB')
    for index in range(24):
        # Below the card's bottom edge, in its middle: darker than white where it has its shadow.
        x = 320 + 640 * (index % 3)
        y = 460 * (index // 3) + 448 - offset
        if 0 <= y < view:
            seen.setdefault(index, set()).add(image.getpixel((x, y))[0] < 250)
    if kind.endswith('pin'):
        pinned.add(image.getpixel((640, 568))[0] < 250)
for index, states in sorted(seen.items()):
    if len(states) != 1:
        print('%s %s card %d changes with the scroll' % (kind, mode, index))
        wrong += 1
shown = ''.join('#' if True in seen[i] else '-' for i in sorted(seen))
print('%s %s: %s' % (kind, mode, shown))
if len(pinned) > 1:
    print('%s %s: the fixed box changes with the scroll' % (kind, mode))
    wrong += 1
if shown[0] != '#' or '-' not in shown:
    print('%s %s: the budget does not leave some cards out and keep the first' % (kind, mode))
    wrong += 1
sys.exit(1 if wrong else 0)
PY
	done
done

# A program computes only on what its region and its shadows' offsets reach: a shadow that blurs past the region and
# moves back in is drawn as with the whole picture.  By hand: a child at x 190..200 of a box 200 wide, the region the
# box, a black shadow moved 30 left with deviation 8: at x 170 it casts what a blur of 190..200 reaches at 200,
# about 0.38 of black over white (gray near 160), and nothing where the child's blur does not reach (x 120).  A blur
# of 30 of a 100 by 60 box cut to the box: about 0.62 of red over white at its middle (green near 97), 0.27 at its
# corner (green near 186), white outside.
cat > "$work/reach.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>body { margin: 0; background: #fff; } .o { position: absolute; }</style>
<svg width="0" height="0" style="position:absolute">
<filter id="back" x="0" y="0" width="1" height="1"><feDropShadow dx="-30" dy="0" stdDeviation="8"/></filter>
<filter id="blur" x="0" y="0" width="1" height="1"><feGaussianBlur stdDeviation="30"/></filter>
</svg>
<div class="o" style="left:100px;top:40px;width:200px;height:60px;filter:url(#back)"><div style="position:absolute;left:190px;top:0;width:10px;height:60px;background:#e00"></div></div>
<div class="o" style="left:400px;top:40px;width:100px;height:60px;background:#e00;filter:url(#blur)"></div>
HTML
for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --output="$work/reach-$mode.ppm" --width=600 --height=160 "$work/reach.html" > "$work/reach-$mode.log" 2>&1; then
		/usr/bin/python3 -I - "$work/reach-$mode.ppm" <<'PY' || { echo "FAIL reach $mode"; status=1; }
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('RGB')
gray = image.getpixel((270, 70))[0]
middle = image.getpixel((450, 70))[1]
corner = image.getpixel((402, 42))[1]
white = [image.getpixel(p) for p in ((220, 70), (270, 30), (505, 70), (450, 105))]
print('reach: shadow %d, blur middle %d, corner %d' % (gray, middle, corner))
ok = 130 <= gray <= 190 and 85 <= middle <= 110 and 170 <= corner <= 200 and all(p == (255, 255, 255) for p in white)
sys.exit(0 if ok else 1)
PY
	else
		echo "FAIL reach $mode (no picture)"; status=1
	fi
done

# A <filter> program's pipelines are made when a program first needs them, only the ones of its passes: none for a
# page of no url(), one for a flood, one more for a transfer function.
pipelines() {
	grep -o 'ZBROWSER STATS drawn.*' "$1" | grep -o 'gpu\.pipeline\.count=[0-9]*' | cut -d= -f2
}
printf '<!DOCTYPE html><style>body{margin:0}div{width:60px;height:40px;background:#e00}</style><div></div>\n' > "$work/pipelines-none.html"
printf '<!DOCTYPE html><svg width=0 height=0><filter id=f><feFlood flood-color=#00f /></filter></svg><div style="width:60px;height:40px;background:#e00;filter:url(#f)"></div>\n' > "$work/pipelines-flood.html"
printf '<!DOCTYPE html><svg width=0 height=0><filter id=f><feComponentTransfer><feFuncR type=linear slope=-1 intercept=1 /></feComponentTransfer></filter></svg><div style="width:60px;height:40px;background:#e00;filter:url(#f)"></div>\n' > "$work/pipelines-transfer.html"
for page in none flood transfer; do
	timeout 90 "$browser" --render-gpu --stats --output="$work/pipelines-$page.ppm" --width=100 --height=80 "$work/pipelines-$page.html" > "$work/pipelines-$page.log" 2>&1 ||
		{ echo "FAIL pipelines $page (no picture)"; status=1; }
done
none=$(pipelines "$work/pipelines-none.log")
flood=$(pipelines "$work/pipelines-flood.log")
transfer=$(pipelines "$work/pipelines-transfer.log")
if [ "$flood" != "$((none + 1))" ] || [ "$transfer" != "$((none + 2))" ]; then
	echo "FAIL pipelines: $none without a url(), $flood for a flood, $transfer for a transfer"; status=1
fi

# A screen full of boxes with the common drop shadow: the GPU draws every one in the first frame (the boxes' passes
# draw in the same few pictures one after another), and it looks as the CPU renderer draws it a few at a time (a
# screen of them is past the CPU's budget).
/usr/bin/python3 -I - "$work" <<'PY' || status=1
import sys
work = sys.argv[1]
head = ('<!DOCTYPE html>\n<meta charset="utf-8">\n<style>body { margin: 0; background: #fff; overflow: hidden; } '
        '.f { position: absolute; background: #fff; border: 1px solid #ccc; box-sizing: border-box; filter: url(#f); } '
        '.f i { display: block; height: 30px; margin: 20px; }</style>\n'
        '<svg width="0" height="0" style="position:absolute"><filter id="f"><feGaussianBlur in="SourceAlpha" stdDeviation="6"/>'
        '<feOffset dx="0" dy="6" result="o"/><feComponentTransfer><feFuncA type="linear" slope=".5"/></feComponentTransfer>'
        '<feMerge><feMergeNode/><feMergeNode in="SourceGraphic"/></feMerge></filter></svg>\n')


def card(index, width, height, across):
    left = 20 + (width + 40) * (index % across)
    top = 20 + (height + 40) * (index // across)
    return ('<div class="f" style="left:%dpx;top:%dpx;width:%dpx;height:%dpx"><i style="background:rgb(%d,%d,%d);width:%dpx"></i></div>\n'
            % (left, top, width, height, (index * 67) % 256, (index * 131) % 256, (index * 29) % 256, 40 + index * 2))


for name, width, height, across, count in (('cards', 248, 240, 10, 60), ('large', 380, 560, 7, 21)):
    open('%s/%s.html' % (work, name), 'w').write(head + ''.join(card(i, width, height, across) for i in range(count)))
    for part in range((count + 3) // 4):
        cards = ''.join(card(i, width, height, across) for i in range(part * 4, min(count, part * 4 + 4)))
        open('%s/%s-part%d.html' % (work, name, part), 'w').write(head + cards)
    with open('%s/%s.layout' % (work, name), 'w') as out:
        out.write('%d %d %d %d\n' % (width, height, across, count))
PY
for screen in cards large; do
	for frames in 1 3; do
		timeout 120 "$browser" --render-gpu --stats --render-frames=$frames --output="$work/$screen-gpu-$frames.ppm" --width=2880 --height=1800 "$work/$screen.html" > "$work/$screen-gpu-$frames.log" 2>&1 ||
			{ echo "FAIL $screen $frames (no picture)"; status=1; }
		gpu_alone "$work/$screen-gpu-$frames.log" "$screen $frames"
	done
	for part in $(seq 0 14); do
		[ -f "$work/$screen-part$part.html" ] || continue
		timeout 120 "$browser" --render --output="$work/$screen-part$part.ppm" --width=2880 --height=1800 "$work/$screen-part$part.html" > "$work/$screen-part$part.log" 2>&1 ||
			{ echo "FAIL $screen part $part (no picture)"; status=1; }
	done
	/usr/bin/python3 -I - "$work" "$screen" <<'PY' || { echo "FAIL $screen"; status=1; }
import sys
from PIL import Image, ImageChops
work, name = sys.argv[1], sys.argv[2]
width, height, across, count = [int(v) for v in open('%s/%s.layout' % (work, name)).read().split()]
full = Image.open('%s/%s-gpu-1.ppm' % (work, name)).convert('RGB')
again = Image.open('%s/%s-gpu-3.ppm' % (work, name)).convert('RGB')
wrong = 0
for index in range(count):
    cpu = Image.open('%s/%s-part%d.ppm' % (work, name, index // 4)).convert('RGB')
    left = (width + 40) * (index % across)
    top = (height + 40) * (index // across)
    cell = (left, top, left + width + 40, top + height + 40)
    worst = max(high for low, high in ImageChops.difference(full.crop(cell), cpu.crop(cell)).getextrema())
    if worst > 3:
        print('%s card %d: cpu and gpu differ by %d' % (name, index, worst))
        wrong += 1
    if full.getpixel((left + 20 + width // 2, top + 20 + height + 4)) == (255, 255, 255):
        print('%s card %d has no shadow' % (name, index))
        wrong += 1
if ImageChops.difference(full, again).getbbox() is not None:
    print('%s: the third frame is not the first' % name)
    wrong += 1
sys.exit(1 if wrong else 0)
PY
done

# Boxes of one size whose filters draw different pictures, mixed with a filter in a filter, a blend and a backdrop:
# drawn together, each looks exactly as it does alone, though its passes draw where another's drew before.  In some,
# a filtered box holds a blend and filtered boxes of its own size, whose passes draw in the picture the box is drawn
# into before the box's own blend and passes do; those look as the CPU renderer draws them.
/usr/bin/python3 -I - "$work" <<'PY' || status=1
import sys
work = sys.argv[1]
head = ('<!DOCTYPE html>\n<meta charset="utf-8">\n<style>body { margin: 0; background: #fff; overflow: hidden; } '
        'div { position: absolute; box-sizing: border-box; } '
        '.b { left: 30px; top: 30px; width: 120px; height: 90px; border: 6px solid #248; background: linear-gradient(90deg, #e00, #0a0, #00c); }</style>\n'
        '<svg width="0" height="0" style="position:absolute">'
        '<filter id="blur"><feGaussianBlur stdDeviation="5"/></filter>'
        '<filter id="move"><feOffset in="SourceAlpha" dx="12" dy="10" result="m"/><feMerge><feMergeNode in="m"/><feMergeNode in="SourceGraphic"/></feMerge></filter>'
        '<filter id="tint"><feFlood flood-color="#fa0" result="f"/><feComposite in="f" in2="SourceAlpha" operator="in"/></filter>'
        '<filter id="mix"><feGaussianBlur stdDeviation="3" result="s"/><feOffset dx="8" dy="0" result="o"/><feBlend in="o" in2="SourceGraphic" mode="screen"/></filter>'
        '<filter id="shift" color-interpolation-filters="sRGB"><feOffset in="SourceAlpha" dx="12" dy="10" result="m"/><feMerge><feMergeNode in="m"/><feMergeNode in="SourceGraphic"/></feMerge></filter>'
        '</svg>\n')
stripes = '<div style="left:0;top:0;width:200px;height:200px;background:repeating-linear-gradient(45deg,#08f 0 14px,#fd0 14px 28px)"></div>'
units = [
    '<div class="b" style="filter:url(#blur)"></div>',
    '<div class="b" style="filter:url(#move)"></div>',
    '<div class="b" style="filter:url(#tint)"></div>',
    '<div class="b" style="filter:url(#mix)"></div>',
    '<div class="b" style="filter:blur(4px)"></div>',
    '<div class="b" style="filter:drop-shadow(8px 8px 4px #000)"></div>',
    '<div class="b" style="filter:url(#move)"><div style="left:10px;top:10px;width:60px;height:40px;background:#909;filter:url(#blur)"></div></div>',
    stripes + '<div class="b" style="filter:url(#blur);mix-blend-mode:multiply"></div>',
    stripes + '<div class="b" style="background:rgba(255,255,255,.3);backdrop-filter:blur(6px)"></div>',
]
inner = lambda style: '<div style="left:-6px;top:-6px;width:120px;height:90px;%s"></div>' % style
blend = '<div style="left:20px;top:10px;width:70px;height:50px;background:#fc3;mix-blend-mode:multiply"></div>'
plain = '<div style="left:50px;top:40px;width:60px;height:30px;background:rgba(255,255,255,.6)"></div>'
box = inner('background:rgba(150,100,50,.6);filter:url(#blur)')
other = inner('background:rgba(0,120,90,.5);filter:url(#tint)')
chains = [blend + box + plain, box + blend + plain, blend + other + box + plain]
units += list(reversed(units))
first_chain = len(units)
units += ['<div class="b" style="filter:url(#shift)">%s</div>' % held for held in chains]
open(work + '/share.chains', 'w').write('%d %d' % (first_chain, len(units)))
across = 9
page = head
for index, unit in enumerate(units):
    cell = '<div style="left:%dpx;top:%dpx;width:200px;height:200px">%s</div>\n' % (200 * (index % across), 200 * (index // across), unit)
    page += cell
    open('%s/share%d.html' % (work, index), 'w').write(head + cell)
open(work + '/share.html', 'w').write(page)
PY
timeout 90 "$browser" --render-gpu --stats --output="$work/share.ppm" --width=1800 --height=600 "$work/share.html" > "$work/share.log" 2>&1 ||
	{ echo "FAIL share (no picture)"; status=1; }
gpu_alone "$work/share.log" share
for index in $(seq 0 20); do
	timeout 90 "$browser" --render-gpu --output="$work/share$index.ppm" --width=1800 --height=600 "$work/share$index.html" > "$work/share$index.log" 2>&1 ||
		{ echo "FAIL share $index (no picture)"; status=1; }
done
for index in $(seq 18 20); do
	timeout 90 "$browser" --render --output="$work/share$index-cpu.ppm" --width=1800 --height=600 "$work/share$index.html" > "$work/share$index-cpu.log" 2>&1 ||
		{ echo "FAIL share $index cpu (no picture)"; status=1; }
done
/usr/bin/python3 -I - "$work" <<'PY' || { echo "FAIL share"; status=1; }
import sys
from PIL import Image, ImageChops
work = sys.argv[1]
full = Image.open(work + '/share.ppm').convert('RGB')
wrong = 0
first_chain, count = [int(v) for v in open(work + '/share.chains').read().split()]
for index in range(first_chain, count):
    alone = Image.open('%s/share%d.ppm' % (work, index)).convert('RGB')
    cpu = Image.open('%s/share%d-cpu.ppm' % (work, index)).convert('RGB')
    worst = max(high for low, high in ImageChops.difference(alone, cpu).getextrema())
    if worst > 3:
        print('share: cell %d: cpu and gpu differ by %d' % (index, worst))
        wrong += 1
for index in range(count):
    alone = Image.open('%s/share%d.ppm' % (work, index)).convert('RGB')
    cell = (200 * (index % 9), 200 * (index // 9), 200 * (index % 9) + 200, 200 * (index // 9) + 200)
    if ImageChops.difference(full.crop(cell), alone.crop(cell)).getbbox() is not None:
        print('share: cell %d differs from itself alone' % index)
        wrong += 1
    if full.crop(cell).getcolors(65536) is not None and len(full.crop(cell).getcolors(65536)) < 2:
        print('share: cell %d is blank' % index)
        wrong += 1
sys.exit(1 if wrong else 0)
PY

# A screen of boxes whose filters are of more passes than one frame takes: the next frames give the rest their
# filters (keeping the ones drawn), none loses its own, and once all have theirs the frames are the same.
/usr/bin/python3 -I - "$work" <<'PY' || status=1
import sys
steps = ''.join('<feOffset dx="1" dy="0"/>' for step in range(28))
page = ('<!DOCTYPE html>\n<meta charset="utf-8">\n<style>body { margin: 0; background: #fff; overflow: hidden; } '
        '.f { position: absolute; width: 248px; height: 240px; background: #c22; filter: url(#f); } '
        '.f i { display: block; height: 30px; margin: 20px; }</style>\n'
        '<svg width="0" height="0" style="position:absolute"><filter id="f">%s</filter></svg>\n') % steps
page += ''.join('<div class="f" style="left:%dpx;top:%dpx"><i style="background:rgb(%d,%d,%d)"></i></div>\n'
                % (20 + 288 * (i % 10), 20 + 280 * (i // 10), (i * 67) % 256, (i * 131) % 256, (i * 29) % 256) for i in range(60))
open(sys.argv[1] + '/long.html', 'w').write(page)
PY
for frames in 1 2 3 4; do
	timeout 120 "$browser" --render-gpu --render-frames=$frames --output="$work/long-$frames.ppm" --width=2880 --height=1800 "$work/long.html" > "$work/long-$frames.log" 2>&1 ||
		{ echo "FAIL long $frames (no picture)"; status=1; }
done
/usr/bin/python3 -I - "$work" <<'PY' || { echo "FAIL long"; status=1; }
import sys
from PIL import Image, ImageChops
pictures = [Image.open('%s/long-%d.ppm' % (sys.argv[1], frames)).convert('RGB') for frames in range(1, 5)]
counts = []
for picture in pictures:
    # A filtered box is moved 28 pixels to the right: its left edge is white, and the box goes past its right edge.
    filtered = 0
    for i in range(60):
        x, y = 20 + 288 * (i % 10), 20 + 280 * (i // 10)
        if picture.getpixel((x + 10, y + 100)) == (255, 255, 255) and picture.getpixel((x + 258, y + 100)) == (204, 34, 34):
            filtered += 1
    counts.append(filtered)
print('long filters: %s boxes filtered at the frames 1 to 4' % counts)
same = ImageChops.difference(pictures[2], pictures[3]).getbbox() is None
sys.exit(0 if counts == sorted(counts) and counts[0] < 60 and counts[2] == 60 and same else 1)
PY

if [ $status -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit $status
