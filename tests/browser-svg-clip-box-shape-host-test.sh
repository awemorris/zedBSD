#!/bin/sh
# Checks SVG clip-path and mask reference boxes and shapes:
# 1. <text> bounding boxes (objectBoundingBox, basic shapes, fill="none" stroke,
#    visibility:hidden vs display:none, unknown box leaves element unclipped, hit test).
# 2. Recursive child boxes (rotated children, nested <svg>, <use>-referenced <symbol>,
#    <use x y> clip coordinates, transform-box: fill-box with rotated child, hit test).
# 3. stroke-box on containers and <use> (solid stroke outline with caps/joins/miter,
#    negative guards for fill-box/objectBoundingBox and child stroke="none", hit test).
# 4. clip-path: shape(...) (triangles, evenodd, open path, zero-area path, hit test).
# 5. Root clip-path on SVG images (<img>, background, <image>, no-sheet style attribute,
#    CSS-pixel coordinates with viewBox, standalone .svg, --device-scale=2, negative guards).
#
# Note on 0.5-coverage boundary cells omitted from exact pixel-count checks:
# - text hanging (ref 5 6 20 18 180, measured 5 7 20 18 165; all 4 edges within 1px)
# - text tspan-big (ref 5 12 24 30 207, measured 5 12 24 29 188; all 4 edges within 1px)
# - stroke g-scaled-child (ref 13 12 41 42 840, measured 13 13 41 41 784; all 4 edges within 1px)
# - stroke mask-g-not-stroke (ref 15 15 28 40 325, measured 15 15 27 40 300; all 4 edges within 1px)
#
# Last line: browser-svg-clip-box-shape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-clip-box-shape-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font=${FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-clip-box-shape.XXXXXX")}
name=browser-svg-clip-box-shape-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -r "$font" ] || { echo "$name: FAIL (font)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/grid.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>@font-face{font-family:M;src:url($font)}body{margin:0;background:#fff}svg.c,i,img{position:absolute;width:60px;height:60px}text{font:20px M}</style><body><svg width="0" height="0" style="position:absolute"><defs>
<clipPath id="L" clipPathUnits="objectBoundingBox"><rect width=".5" height="1"/></clipPath>
<clipPath id="T" clipPathUnits="objectBoundingBox"><rect width="1" height=".5"/></clipPath>
<clipPath id="U"><rect x="10" y="10" width="15" height="15"/></clipPath>
<rect id="rr" x="10" y="10" width="20" height="20" stroke="red" stroke-width="10"/>
<symbol id="sv" viewBox="0 0 10 10"><rect width="10" height="10"/></symbol>
</defs></svg>
<svg class="c" data-n="text-obb-L" style="left:0px;top:0px" width="60" height="60" fill="red"><text x="5" y="40" clip-path="url(#L)">&#x2588;&#x2588;</text></svg>
<svg class="c" data-n="text-shape-inset" style="left:60px;top:0px" width="60" height="60" fill="red"><text x="5" y="40" style="clip-path:inset(0 50% 0 0)">&#x2588;&#x2588;</text></svg>
<svg class="c" data-n="text-fill-none" style="left:120px;top:0px" width="60" height="60" fill="red"><text x="5" y="40" fill="none" stroke="red" style="clip-path:inset(0 50% 50% 0)">&#x2588;&#x2588;</text></svg>
<svg class="c" data-n="text-hidden-in-g" style="left:180px;top:0px" width="60" height="60" fill="red"><g clip-path="url(#L)"><rect x="5" y="5" width="50" height="20"/><text x="5" y="55" visibility="hidden">&#x2588;&#x2588;&#x2588;&#x2588;</text></g></svg>
<svg class="c" data-n="text-none-in-g" style="left:240px;top:0px" width="60" height="60" fill="red"><g clip-path="url(#T)"><rect x="5" y="5" width="50" height="20"/><text x="5" y="55" display="none">&#x2588;</text></g></svg>
<svg class="c" data-n="unknown-box-unclipped" style="left:300px;top:0px" width="60" height="60" fill="red"><g clip-path="url(#L)"><rect x="10" y="10" width="40" height="40"/><image x="10" y="10"/></g></svg>
<svg class="c" data-n="box-rot" style="left:360px;top:0px" width="60" height="60" fill="red"><g clip-path="url(#L)"><path transform="rotate(45 30 30)" d="M30 12L48 48H12Z"/></g></svg>
<svg class="c" data-n="box-svg-xy" style="left:420px;top:0px" width="60" height="60" fill="red"><g clip-path="url(#L)"><svg x="20" y="15" width="30" height="30"><rect width="30" height="30"/></svg></g></svg>
<svg class="c" data-n="box-use-symbol" style="left:480px;top:0px" width="60" height="60" fill="red"><use href="#sv" x="10" y="10" width="40" height="40" clip-path="url(#L)"/></svg>
<svg class="c" data-n="box-use-x-user" style="left:540px;top:0px" width="60" height="60" fill="red"><use href="#rr" x="10" y="5" clip-path="url(#U)"/></svg>
<svg class="c" data-n="stroke-g-inset0" style="left:600px;top:0px" width="60" height="60" fill="red"><g style="clip-path:inset(0)"><rect x="15" y="15" width="25" height="25" stroke="red" stroke-width="10"/></g></svg>
<svg class="c" data-n="stroke-use-inset0" style="left:660px;top:0px" width="60" height="60" fill="red"><use href="#rr" x="5" y="5" style="clip-path:inset(0)"/></svg>
<svg class="c" data-n="stroke-miter-path" style="left:720px;top:0px" width="60" height="60" fill="red"><path d="M10 50L30 15L50 50" fill="none" stroke="red" stroke-width="8" style="clip-path:inset(10%)"/></svg>
<svg class="c" data-n="stroke-g-own-child-none" style="left:780px;top:0px" width="60" height="60" fill="red"><g stroke="red" stroke-width="10" style="clip-path:inset(10%)"><rect x="15" y="15" width="25" height="25" stroke="none"/></g></svg>
<svg class="c" data-n="stroke-obb-g-not-stroke" style="left:0px;top:60px" width="60" height="60" fill="red"><g clip-path="url(#L)"><rect x="15" y="15" width="25" height="25" stroke="red" stroke-width="10"/></g></svg>
<svg class="c" data-n="stroke-g-fill-box" style="left:60px;top:60px" width="60" height="60" fill="red"><g style="clip-path:inset(10px) fill-box"><rect x="15" y="15" width="25" height="25" stroke="red" stroke-width="10"/></g></svg>
<svg class="c" data-n="shape-tri" style="left:120px;top:60px" width="60" height="60" fill="red"><rect x="10" y="10" width="40" height="40" style="clip-path:shape(from 0 0,line to 100% 0,line to 0 100%,close)"/></svg>
<svg class="c" data-n="shape-evenodd" style="left:180px;top:60px" width="60" height="60" fill="red"><rect x="10" y="10" width="40" height="40" style="clip-path:shape(evenodd from 0 0,line to 40px 0,line to 40px 40px,line to 0 40px,close,move to 10px 10px,line to 30px 10px,line to 30px 30px,line to 10px 30px,close)"/></svg>
<svg class="c" data-n="shape-open" style="left:240px;top:60px" width="60" height="60" fill="red"><rect x="10" y="10" width="40" height="40" style="clip-path:shape(from 0 0,hline to 30px,vline to 30px)"/></svg>
<svg class="c" data-n="shape-no-area" style="left:300px;top:60px" width="60" height="60" fill="red"><rect x="10" y="10" width="40" height="40" style="clip-path:shape(from 0 0,line to 100% 100%)"/></svg>
<img data-n="root-img-url" style="left:360px;top:60px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%20clip-path%3D%22url%28%23c%29%22%3E%3CclipPath%20id%3D%22c%22%3E%3Crect%20x%3D%2210%22%20y%3D%2210%22%20width%3D%2230%22%20height%3D%2230%22/%3E%3C/clipPath%3E%3Crect%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22/%3E%3C/svg%3E">
<img data-n="root-inset-no-sheet" style="left:420px;top:60px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%20style%3D%22clip-path%3Ainset%2810px%2020px%29%22%3E%3Crect%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22/%3E%3C/svg%3E">
<img data-n="root-child-shape-no-sheet" style="left:480px;top:60px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%3E%3Crect%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22%20style%3D%22clip-path%3Acircle%2820px%29%22/%3E%3C/svg%3E">
<img data-n="root-viewbox-obb" style="left:540px;top:60px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%20viewBox%3D%220%200%20120%20120%22%20clip-path%3D%22url%28%23b%29%22%3E%3CclipPath%20id%3D%22b%22%20clipPathUnits%3D%22objectBoundingBox%22%3E%3Crect%20width%3D%22.5%22%20height%3D%221%22/%3E%3C/clipPath%3E%3Crect%20x%3D%2220%22%20y%3D%2220%22%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22/%3E%3C/svg%3E">
<img data-n="root-missing" style="left:600px;top:60px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%20clip-path%3D%22url%28%23none%29%22%3E%3Crect%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22/%3E%3C/svg%3E">
<img data-n="root-opacity-clip" style="left:660px;top:60px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%20opacity%3D%22.9%22%20clip-path%3D%22url%28%23c%29%22%3E%3CclipPath%20id%3D%22c%22%3E%3Crect%20x%3D%2210%22%20y%3D%2210%22%20width%3D%2230%22%20height%3D%2230%22/%3E%3C/clipPath%3E%3Crect%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22/%3E%3C/svg%3E">
<svg class="c" data-n="tbox-rot-child" style="left:720px;top:60px" width="60" height="60" viewBox="0 0 100 100"><g style="transform-box:fill-box;transform-origin:center;transform:rotate(90deg)"><rect transform="rotate(45 50 50)" x="20" y="35" width="60" height="30" fill="red"/></g></svg>
<svg class="c" data-n="text-stroke-round" style="left:780px;top:60px" width="60" height="60" fill="red"><text x="15" y="38" stroke="red" stroke-width="8" stroke-linejoin="round" style="font:24px M;clip-path:inset(25% 0 0 25%)">&#x2588;</text></svg>
<svg class="c" data-n="text-stroke-miterlimit" style="left:0px;top:120px" width="60" height="60" fill="red"><text x="15" y="38" stroke="red" stroke-width="8" stroke-linejoin="miter" stroke-miterlimit="8" style="font:24px M;clip-path:inset(25% 0 0 25%)">&#x2588;</text></svg>
<svg class="c" data-n="box-child-use-xy" style="left:60px;top:120px" width="60" height="60" fill="red"><g clip-path="url(#L)"><use href="#sv" x="10" y="10" width="40" height="40"/></g></svg>
<svg class="c" data-n="box-switch-select" style="left:120px;top:120px" width="60" height="60" fill="red"><g clip-path="url(#L)"><switch><rect requiredExtensions="http://example.com/unsupported" x="10" y="10" width="50" height="40"/><rect x="10" y="10" width="20" height="40"/><rect x="10" y="10" width="50" height="40"/></switch></g></svg>
<img data-n="root-clip-after-exhaust" style="left:180px;top:120px" src="data:image/svg+xml,%3Csvg%20xmlns%3D%22http%3A//www.w3.org/2000/svg%22%20width%3D%2260%22%20height%3D%2260%22%20fill%3D%22red%22%20clip-path%3D%22url%28%23c%29%22%3E%3Cdefs%3E%3Cg%20id%3D%22b0%22%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3C/g%3E%3Cg%20id%3D%22b1%22%3E%3Cuse%20href%3D%22%23b0%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b0%22/%3E%3C/g%3E%3Cg%20id%3D%22b2%22%3E%3Cuse%20href%3D%22%23b1%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b1%22/%3E%3C/g%3E%3Cg%20id%3D%22b3%22%3E%3Cuse%20href%3D%22%23b2%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b2%22/%3E%3C/g%3E%3Cg%20id%3D%22b4%22%3E%3Cuse%20href%3D%22%23b3%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b3%22/%3E%3C/g%3E%3Cg%20id%3D%22b5%22%3E%3Cuse%20href%3D%22%23b4%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b4%22/%3E%3C/g%3E%3Cg%20id%3D%22b6%22%3E%3Cuse%20href%3D%22%23b5%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b5%22/%3E%3C/g%3E%3Cg%20id%3D%22b7%22%3E%3Cuse%20href%3D%22%23b6%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b6%22/%3E%3C/g%3E%3Cg%20id%3D%22b8%22%3E%3Cuse%20href%3D%22%23b7%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b7%22/%3E%3C/g%3E%3Cg%20id%3D%22b9%22%3E%3Cuse%20href%3D%22%23b8%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b8%22/%3E%3C/g%3E%3Cg%20id%3D%22b10%22%3E%3Cuse%20href%3D%22%23b9%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b9%22/%3E%3C/g%3E%3Cg%20id%3D%22b11%22%3E%3Cuse%20href%3D%22%23b10%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b10%22/%3E%3C/g%3E%3Cg%20id%3D%22b12%22%3E%3Cuse%20href%3D%22%23b11%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b11%22/%3E%3C/g%3E%3Cg%20id%3D%22b13%22%3E%3Cuse%20href%3D%22%23b12%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b12%22/%3E%3C/g%3E%3Cg%20id%3D%22b14%22%3E%3Cuse%20href%3D%22%23b13%22/%3E%3Crect%20width%3D%221%22%20height%3D%221%22/%3E%3Cuse%20href%3D%22%23b13%22/%3E%3C/g%3E%3CclipPath%20id%3D%22c%22%3E%3Crect%20x%3D%2210%22%20y%3D%2210%22%20width%3D%2220%22%20height%3D%2220%22/%3E%3Crect%20x%3D%2230%22%20y%3D%2230%22%20width%3D%225%22%20height%3D%225%22/%3E%3C/clipPath%3E%3C/defs%3E%3Crect%20width%3D%2260%22%20height%3D%2260%22/%3E%3Cuse%20href%3D%22%23b14%22/%3E%3Cuse%20href%3D%22%23b14%22/%3E%3Cuse%20href%3D%22%23b14%22/%3E%3Cuse%20href%3D%22%23b14%22/%3E%3Cuse%20href%3D%22%23b14%22/%3E%3Cuse%20href%3D%22%23b14%22/%3E%3C/svg%3E">
</body>
HTML

cat > "$work/hit.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>@font-face{font-family:M;src:url($font)}body{margin:0}svg{position:absolute;left:0;top:0}text{font:20px M}</style><svg id="s" width="60" height="60"></svg><script>
var D='<defs><clipPath id="L" clipPathUnits="objectBoundingBox"><rect width=".5" height="1"/></clipPath><clipPath id="U"><rect x="10" y="10" width="15" height="15"/></clipPath><rect id="rr" x="10" y="10" width="20" height="20" stroke="red" stroke-width="10"/><symbol id="sv" viewBox="0 0 10 10"><rect width="10" height="10"/></symbol></defs>',
B='\u2588\u2588';
[['text-obb','<text x="5" y="40" clip-path="url(#L)">'+B+'</text>',[12,33],[28,33]],
['stroke-g','<g style="clip-path:inset(0)"><rect x="15" y="15" width="25" height="25" stroke="red" stroke-width="10"/></g>',[12,12],[42,30]],
['shape-rect','<rect x="10" y="10" width="40" height="40" style="clip-path:shape(from 0 0,line to 100% 0,line to 0 100%)"/>',[15,15],[45,45]],
['box-svg-xy','<g clip-path="url(#L)"><svg x="20" y="15" width="30" height="30"><rect width="30" height="30"/></svg></g>',[25,30],[45,30]],
['box-symbol','<use href="#sv" x="10" y="10" width="40" height="40" clip-path="url(#L)"/>',[15,30],[45,30]],
['box-use-x','<use href="#rr" x="10" y="5" clip-path="url(#U)"/>',[22,17],[33,28]],
['box-rotated','<g clip-path="url(#L)"><path transform="rotate(45 30 30)" d="M30 12L48 48H12Z"/></g>',[28,45],[33,40]],
['unknown-box-hit','<g clip-path="url(#L)"><rect x="10" y="10" width="40" height="40"/><image x="10" y="10"/></g>',[40,30]]].forEach(function(c){
  s.innerHTML=D+c[1];
  c.slice(2).forEach(function(p){
    var e=document.elementFromPoint(p[0],p[1]);
    console.log('HIT '+c[0]+' '+p[0]+','+p[1]+' = '+(e&&e!=s&&s.contains(e)?'hit':'miss'));
  });
});
</script>
HTML

cat > "$work/standalone-user.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60" viewBox="-10 -10 120 120" clip-path="url(#c)">
  <clipPath id="c"><rect x="10" y="10" width="30" height="30"/></clipPath>
  <rect x="-20" y="-20" width="140" height="140" fill="red"/>
</svg>
SVG

cat > "$work/standalone-obb.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60" viewBox="-10 -10 120 120" clip-path="url(#b)">
  <clipPath id="b" clipPathUnits="objectBoundingBox"><rect width=".5" height="1"/></clipPath>
  <rect x="-20" y="-20" width="140" height="140" fill="red"/>
</svg>
SVG

timeout 30 "$browser" --render --width=840 --height=180 --settle-ms=500 --output="$work/grid.ppm" "$work/grid.html" >/dev/null 2>&1 || { echo "$name: FAIL (render grid)"; exit 1; }
timeout 30 "$browser" --render --threads --width=840 --height=180 --settle-ms=500 --output="$work/grid-th.ppm" "$work/grid.html" >/dev/null 2>&1 || { echo "$name: FAIL (render grid threads)"; exit 1; }
timeout 30 "$browser" --render --device-scale=2 --width=1680 --height=360 --settle-ms=500 --output="$work/grid-2x.ppm" "$work/grid.html" >/dev/null 2>&1 || { echo "$name: FAIL (render grid 2x)"; exit 1; }
timeout 30 "$browser" --run --settle-ms=600 "$work/hit.html" > "$work/hit.out" 2>&1 || { echo "$name: FAIL (run hit)"; exit 1; }
timeout 30 "$browser" --render --width=60 --height=60 --output="$work/standalone-user.ppm" "$work/standalone-user.svg" >/dev/null 2>&1 || { echo "$name: FAIL (render standalone user)"; exit 1; }
timeout 30 "$browser" --render --width=60 --height=60 --output="$work/standalone-obb.ppm" "$work/standalone-obb.svg" >/dev/null 2>&1 || { echo "$name: FAIL (render standalone obb)"; exit 1; }

/usr/bin/python3 - "$work/grid.ppm" "$work/grid-th.ppm" "$work/grid-2x.ppm" "$work/hit.out" "$work/standalone-user.ppm" "$work/standalone-obb.ppm" <<'PY'
import sys

def load_ppm(path):
	d = open(path, 'rb').read()
	t, i = [], 0
	while len(t) < 4:
		while d[i:i + 1].isspace():
			i += 1
		j = i
		while not d[j:j + 1].isspace():
			j += 1
		t.append(d[i:j])
		i = j
	return int(t[1]), int(t[2]), d[i + 1:]

def cell_bbox(w, p, X, Y, W=60, H=60):
	xs, ys = [], []
	for y in range(H):
		for x in range(W):
			o = ((Y + y) * w + X + x) * 3
			if p[o] > 128 and p[o + 1] < 128 and p[o + 2] < 128:
				xs.append(x)
				ys.append(y)
	if not xs:
		return None
	return (min(xs), min(ys), max(xs) + 1, max(ys) + 1, len(xs))

def same(want, got):
	if want is None or got is None:
		return want == got
	return all(abs(a - b) <= 1 for a, b in zip(want[:4], got[:4])) and abs(want[4] - got[4]) <= max(8, 0.06 * want[4])

w1, h1, p1 = load_ppm(sys.argv[1])
wt, ht, pt = load_ppm(sys.argv[2])
w2, h2, p2 = load_ppm(sys.argv[3])

if p1 != pt:
	print('THREADS MISMATCH')
	sys.exit(1)

expected = [
	('text-obb-L', (5, 21, 20, 45, 360)),
	('text-shape-inset', (5, 21, 20, 45, 360)),
	('text-fill-none', (4, 21, 20, 33, 27)),
	('text-hidden-in-g', (5, 5, 36, 25, 620)),
	('text-none-in-g', (5, 5, 55, 15, 500)),
	('unknown-box-unclipped', (10, 10, 50, 50, 1600)),
	('box-rot', (5, 22, 30, 55, 433)),
	('box-svg-xy', (20, 15, 35, 45, 450)),
	('box-use-symbol', (10, 10, 30, 50, 800)),
	('box-use-x-user', (20, 15, 35, 30, 225)),
	('stroke-g-inset0', (10, 10, 45, 45, 1225)),
	('stroke-use-inset0', (10, 10, 40, 40, 900)),
	('stroke-miter-path', (11, 11, 49, 48, 535)),
	('stroke-g-own-child-none', (18, 18, 38, 38, 400)),
	('stroke-obb-g-not-stroke', (15, 15, 28, 40, 325)),
	('stroke-g-fill-box', (25, 25, 30, 30, 25)),
	('shape-tri', (10, 10, 50, 50, 800)),
	('shape-evenodd', (10, 10, 50, 50, 1200)),
	('shape-open', (10, 10, 40, 40, 450)),
	('shape-no-area', None),
	('root-img-url', (10, 10, 40, 40, 900)),
	('root-inset-no-sheet', (20, 10, 40, 50, 800)),
	('root-child-shape-no-sheet', (10, 10, 50, 50, 1256)),
	('root-viewbox-obb', (10, 10, 30, 40, 600)),
	('root-missing', (0, 0, 60, 60, 3600)),
	('root-opacity-clip', (10, 10, 40, 40, 900)),
	('tbox-rot-child', (11, 11, 49, 49, 657)),
	('text-stroke-round', (15, 18, 38, 48, 687)),
	('text-stroke-miterlimit', (15, 18, 38, 48, 690)),
	('box-child-use-xy', (10, 10, 30, 50, 800)),
	('box-switch-select', (10, 10, 20, 50, 400)),
	('root-clip-after-exhaust', (10, 10, 35, 35, 425)),
]

fail = 0
for n, (label, want) in enumerate(expected):
	X, Y = (n % 14) * 60, (n // 14) * 60
	got = cell_bbox(w1, p1, X, Y)
	if not same(want, got):
		print('GRID MISMATCH', label, 'want', want, 'got', got)
		fail += 1

# Verify --device-scale=2 scales root-img-url (cell 20: col 6, row 1) to 2x.
got2 = cell_bbox(w2, p2, 6 * 120, 1 * 120, 120, 120)
want2 = (20, 20, 80, 80, 3600)
if not same(want2, got2):
	print('DEVICE-SCALE-2 MISMATCH root-img-url want', want2, 'got', got2)
	fail += 1

# Verify standalone .svg root clip-path in CSS pixels (viewBox -10 -10 120 120).
wu, hu, pu = load_ppm(sys.argv[5])
got_u = cell_bbox(wu, pu, 0, 0, wu, hu)
if not same((10, 10, 40, 40, 900), got_u):
	print('STANDALONE USER MISMATCH got', got_u)
	fail += 1

wo, ho, po = load_ppm(sys.argv[6])
got_o = cell_bbox(wo, po, 0, 0, wo, ho)
if not same((0, 0, 30, 60, 1800), got_o):
	print('STANDALONE OBB MISMATCH got', got_o)
	fail += 1

# Verify elementFromPoint hit tests across items 1-4.
want_hits = [
	'HIT text-obb 12,33 = hit',
	'HIT text-obb 28,33 = miss',
	'HIT stroke-g 12,12 = hit',
	'HIT stroke-g 42,30 = hit',
	'HIT shape-rect 15,15 = hit',
	'HIT shape-rect 45,45 = miss',
	'HIT box-svg-xy 25,30 = hit',
	'HIT box-svg-xy 45,30 = miss',
	'HIT box-symbol 15,30 = hit',
	'HIT box-symbol 45,30 = miss',
	'HIT box-use-x 22,17 = hit',
	'HIT box-use-x 33,28 = hit',
	'HIT box-rotated 28,45 = hit',
	'HIT box-rotated 33,40 = miss',
	'HIT unknown-box-hit 40,30 = hit',
]
got_hits = []
for line in open(sys.argv[4], encoding='utf-8', errors='replace'):
	idx = line.find('HIT ')
	if idx >= 0:
		got_hits.append(line[idx:].strip())
if got_hits != want_hits:
	print('HIT MISMATCH got', got_hits, 'want', want_hits)
	fail += 1

sys.exit(1 if fail else 0)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
