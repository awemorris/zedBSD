#!/bin/sh
# Checks filter: url(#id) of HTML boxes on the Linux host, on the CPU and the
# GPU renderer: the reference box (descendants, shadows, overflow, hidden and
# clear boxes), the default and the userSpaceOnUse region, zoom and transform
# scales, opacity on the box and around it, the cases that leave the box plain,
# lists of functions and urls, the color spaces, a replaced box, a frame, a
# nested filter, a repeated drawing and a view transition's old image.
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

for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --output="$work/$mode.ppm" --width=800 --height=420 "$work/page.html" > "$work/$mode.log" 2>&1; then
		/usr/bin/python3 -I "$work/check.py" "$work/$mode.ppm" || { echo "FAIL $mode"; status=1; }
	else
		echo "FAIL $mode (no picture)"; status=1
	fi
done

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

# A frame scaled by its box scales the filter program painted into it.
cat > "$work/scaled.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>body { margin: 0; background: #fff; }</style>
<iframe style="position:absolute;left:100px;top:100px;width:100px;height:80px;border:0;transform:scale(2,1.5)" srcdoc="<style>body{margin:0;background:#fff}</style><svg width=0 height=0 style='position:absolute'><filter id=u filterUnits='userSpaceOnUse' x='10' y='5' width='20' height='20'><feFlood flood-color=#00f /></filter></svg><div style='position:absolute;left:10px;top:10px;width:60px;height:40px;background:#e00;filter:url(#u)'></div>"></iframe>
HTML
for mode in render render-gpu; do
	if timeout 90 "$browser" --$mode --output="$work/scaled-$mode.ppm" --width=300 --height=250 "$work/scaled.html" > "$work/scaled-$mode.log" 2>&1; then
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
	if timeout 90 "$browser" --$mode --render-frames=8 --output="$work/turning-$mode.ppm" --width=200 --height=100 "$work/turning.html" > "$work/turning-$mode.log" 2>&1; then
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
	if timeout 90 "$browser" --$mode --settle-ms=1000 --output="$work/transition-$mode.ppm" --width=200 --height=100 "$work/transition.html" > "$work/transition-$mode.log" 2>&1; then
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

if [ $status -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit $status
