#!/bin/sh
# Checks the filter of an SVG element on the Linux host: the CSS filter
# functions from a style attribute, a style sheet, the filter attribute and a
# script's change, on a shape, a group, a <use> and an SVG image, with a clip
# path and an opacity, in a scaled viewBox, and a url() that names nothing.
# Then url() filters of <filter> elements (page-url and page-primitives): the
# primitives, the region and units, the color spaces, subregions and the cases
# that draw nothing or draw the element plain.  Then page-style: a style sheet's
# change of a flood color in another svg's <filter>, drawn again; page-budget:
# a clip path after more filters than a picture's layers allow; and page-merge:
# a feMerge of too many nodes, which leaves the element plain.
# The expected colors are the ones Chromium draws.
# Last line: browser-svg-filter-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-filter-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-filter.XXXXXX")}
name=browser-svg-filter-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  svg { position: absolute; width: 60px; height: 60px; }
  .sheet-gray { filter: grayscale(1); }
  img { position: absolute; }
</style>
<body>
<!-- 0: blur of a style attribute -->
<svg style="left:10px;top:10px" width="60" height="60">
  <rect x="15" y="15" width="30" height="30" fill="#080" style="filter: blur(5px)"/>
</svg>
<!-- 1: grayscale of a style sheet -->
<svg style="left:80px;top:10px" width="60" height="60">
  <rect class="sheet-gray" x="10" y="10" width="40" height="40" fill="#e00"/>
</svg>
<!-- 2: drop-shadow of a style attribute -->
<svg style="left:150px;top:10px" width="60" height="60">
  <rect x="5" y="5" width="30" height="30" fill="#e00" style="filter: drop-shadow(15px 15px 0 #00f)"/>
</svg>
<!-- 3: the filter attribute -->
<svg style="left:220px;top:10px" width="60" height="60">
  <rect x="15" y="15" width="30" height="30" fill="#00e" filter="blur(4px)"/>
</svg>
<!-- 4: a group of two shapes: a drop shadow of the group -->
<svg style="left:290px;top:10px" width="60" height="60">
  <g style="filter: drop-shadow(10px 10px 0 #000)">
    <rect x="5" y="5" width="20" height="20" fill="#e00"/>
    <rect x="15" y="15" width="20" height="20" fill="#080"/>
  </g>
</svg>
<!-- 5: a filter with a clip path and an opacity -->
<svg style="left:360px;top:10px" width="60" height="60">
  <clipPath id="c5"><rect x="0" y="0" width="30" height="60"/></clipPath>
  <rect x="10" y="10" width="40" height="40" fill="#e00" opacity="0.5" clip-path="url(#c5)" style="filter: grayscale(1)"/>
</svg>
<!-- 6: a use with a filter -->
<svg style="left:430px;top:10px" width="60" height="60">
  <defs><rect id="r6" width="30" height="30" fill="#080"/></defs>
  <use href="#r6" x="15" y="15" style="filter: blur(4px)"/>
</svg>
<!-- 7: a blur in a viewBox drawn at twice its size -->
<svg style="left:10px;top:80px" viewBox="0 0 30 30" width="60" height="60">
  <rect x="7" y="7" width="15" height="15" fill="#000" style="filter: blur(2px)"/>
</svg>
<!-- 8: a url() that names nothing draws the shape -->
<svg style="left:80px;top:80px" width="60" height="60">
  <rect x="10" y="10" width="40" height="40" fill="#080" filter="url(#nothing)"/>
</svg>
<!-- 9: two color functions, one after the other -->
<svg style="left:150px;top:80px" width="60" height="60">
  <rect x="10" y="10" width="40" height="40" fill="#e00" style="filter: saturate(0) brightness(1.5)"/>
</svg>
<!-- 10: a change of the filter by a script draws again -->
<svg style="left:220px;top:80px" width="60" height="60">
  <rect id="r10" x="10" y="10" width="40" height="40" fill="#e00"/>
</svg>
<!-- 11: an image of an svg, filtered by its style attribute -->
<img src="image-style.svg" style="left:290px;top:80px" width="60" height="60">
<!-- 12: an image of an svg, filtered by the attribute -->
<img src="image-attr.svg" style="left:360px;top:80px" width="60" height="60">
<script>
setTimeout(function () {
  document.getElementById('r10').style.filter = 'grayscale(1)';
}, 50);
</script>
</body>
HTML

cat > "$work/image-style.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60">
  <rect x="10" y="10" width="40" height="40" fill="#00e" style="filter: grayscale(1)"/>
</svg>
SVG

cat > "$work/image-attr.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60">
  <rect x="15" y="15" width="30" height="30" fill="#080" filter="blur(5px)"/>
</svg>
SVG

cat > "$work/page-url.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>body { margin: 0; background: #fff; } svg, img { position: absolute; }</style>
<body>
<svg style="left:10px;top:10px" width="60" height="60" ><filter id="f0"><feGaussianBlur stdDeviation="4"/></filter><rect x="15" y="15" width="30" height="30" fill="#080" filter="url(#f0)"/></svg>
<svg style="left:80px;top:10px" width="60" height="60" ><filter id="f1" x="-50%" y="-50%" width="200%" height="200%"><feOffset in="SourceAlpha" dx="10" dy="10" result="o"/><feFlood flood-color="#00f" flood-opacity="0.5" result="c"/><feComposite in="c" in2="o" operator="in" result="s"/><feMerge><feMergeNode in="s"/><feMergeNode in="SourceGraphic"/></feMerge></filter><rect x="10" y="10" width="25" height="25" fill="#e00" filter="url(#f1)"/></svg>
<svg style="left:150px;top:10px" width="60" height="60" ><filter id="f2"><feColorMatrix type="saturate" values="0"/></filter><rect x="10" y="10" width="40" height="40" fill="#e00" filter="url(#f2)"/></svg>
<svg style="left:220px;top:10px" width="60" height="60" ><filter id="f3" x="-50%" y="-50%" width="200%" height="200%"><feDropShadow dx="12" dy="12" stdDeviation="2" flood-color="#00f"/></filter><rect x="8" y="8" width="24" height="24" fill="#e00" filter="url(#f3)"/></svg>
<svg style="left:290px;top:10px" width="60" height="60" ><filter id="f4" filterUnits="userSpaceOnUse" x="0" y="0" width="60" height="60"><feGaussianBlur stdDeviation="5 0"/></filter><rect x="20" y="20" width="20" height="20" fill="#000" filter="url(#f4)"/></svg>
<svg style="left:360px;top:10px" width="60" height="60" ><filter id="f5"><feGaussianBlur id="b5" stdDeviation="0"/></filter><rect x="15" y="15" width="30" height="30" fill="#080" filter="url(#f5)"/></svg>
<svg style="left:430px;top:10px" width="60" height="60" ><filter id="f6"><feColorMatrix type="saturate" values="0"/></filter><clipPath id="c6"><rect x="0" y="0" width="30" height="60"/></clipPath><rect x="10" y="10" width="40" height="40" fill="#e00" opacity="0.5" clip-path="url(#c6)" filter="url(#f6)"/></svg>
<svg style="left:10px;top:80px" width="60" height="60" ><defs><rect id="r7" width="30" height="30" fill="#080"/></defs><filter id="f7"><feGaussianBlur stdDeviation="3"/></filter><use href="#r7" x="15" y="15" filter="url(#f7)"/></svg>
<svg style="left:80px;top:80px" width="60" height="60" viewBox="0 0 30 30"><filter id="f8"><feGaussianBlur stdDeviation="1.5"/></filter><rect x="7" y="7" width="15" height="15" fill="#000" filter="url(#f8)"/></svg>
<img src="image-url.svg" style="left:150px;top:80px" width="60" height="60">
<svg style="left:220px;top:80px" width="60" height="60" ><filter id="f10" color-interpolation-filters="sRGB"><feFlood flood-color="#88f" result="f"/><feBlend in="SourceGraphic" in2="f" mode="multiply"/></filter><rect x="10" y="10" width="40" height="40" fill="#cc8844" filter="url(#f10)"/></svg>
<svg style="left:290px;top:80px" width="60" height="60" ><filter id="f11" color-interpolation-filters="sRGB"><feComponentTransfer><feFuncR type="table" tableValues="1 0"/><feFuncG type="table" tableValues="1 0"/><feFuncB type="discrete" tableValues="1 0.5 0"/></feComponentTransfer></filter><rect x="10" y="10" width="40" height="40" fill="#e08040" filter="url(#f11)"/></svg>
<svg style="left:360px;top:80px" width="60" height="60" ><filter id="f12"><feFlood flood-color="#00f" x="20" y="20" width="10" height="10"/></filter><rect x="10" y="10" width="40" height="40" fill="#e00" filter="url(#f12)"/></svg>
<svg style="left:430px;top:80px" width="60" height="60" ><filter id="f13" filterUnits="userSpaceOnUse" x="10" y="10" width="30" height="30"><feFlood flood-color="#080"/></filter><g filter="url(#f13)"></g></svg>
<svg style="left:10px;top:150px" width="60" height="60" ><filter id="f14"></filter><rect x="10" y="10" width="40" height="40" fill="#e00" filter="url(#f14)"/></svg>
<svg style="left:80px;top:150px" width="60" height="60" ><filter id="f15"><feComponentTransfer><feFuncG type="linear" slope="0.5"/></feComponentTransfer></filter><filter id="s15" color-interpolation-filters="sRGB"><feComponentTransfer><feFuncG type="linear" slope="0.5"/></feComponentTransfer></filter><rect x="5" y="10" width="20" height="40" fill="#0e0" filter="url(#f15)"/><rect x="35" y="10" width="20" height="40" fill="#0e0" filter="url(#s15)"/></svg>
<svg style="left:150px;top:150px" width="60" height="60" ><g id="f16"></g><rect x="10" y="10" width="40" height="40" fill="#080" filter="url(#f16)"/></svg>
<svg style="left:220px;top:150px" width="60" height="60" ><filter id="f17" color-interpolation-filters="sRGB"><feFlood flood-color="#4080c0" result="f"/><feComposite in="SourceGraphic" in2="f" operator="arithmetic" k1="0.5" k2="0.25" k3="0.25" k4="0.1"/></filter><rect x="10" y="10" width="40" height="40" fill="#c08040" filter="url(#f17)"/></svg>
<svg style="left:290px;top:150px" width="60" height="60" ><filter id="f18" primitiveUnits="objectBoundingBox"><feGaussianBlur stdDeviation="0.1"/></filter><rect x="15" y="15" width="30" height="30" fill="#000" filter="url(#f18)"/></svg>
<svg style="left:360px;top:150px" width="60" height="60" ><filter id="f19" x="-50%" y="-50%" width="200%" height="200%" color-interpolation-filters="sRGB"><feOffset dx="10"/></filter><rect x="10" y="10" width="20" height="40" fill="#e00" style="filter: url(#f19) grayscale(1)"/></svg>
<svg style="left:430px;top:150px" width="60" height="60" ><filter id="f20" color-interpolation-filters="sRGB"><feFlood flood-color="#642" result="a"/><feBlend in="SourceGraphic" in2="a" mode="screen" result="s"/><feFlood flood-color="#888" result="b"/><feBlend in="s" in2="b" mode="darken"/></filter><rect x="10" y="10" width="40" height="40" fill="#48c" filter="url(#f20)"/></svg>
<script>setTimeout(function () { document.getElementById('b5').setAttribute('stdDeviation', '4'); }, 50);</script>
</body>
HTML

cat > "$work/image-url.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="60">
  <filter id="f"><feGaussianBlur stdDeviation="4"/></filter>
  <rect x="15" y="15" width="30" height="30" fill="#00e" filter="url(#f)"/>
</svg>
SVG

cat > "$work/page-primitives.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>body { margin: 0; background: #fff; } svg { position: absolute; }</style>
<body>
<svg style="left:10px;top:10px" width="60" height="60" ><filter id="g0"><feGaussianBlur stdDeviation="3"/></filter><g filter="url(#g0)"><rect x="5" y="5" width="25" height="25" fill="#e00"/><rect x="25" y="25" width="25" height="25" fill="#00e"/></g></svg>
<svg style="left:80px;top:10px" width="60" height="60" ><filter id="g1"><feFlood flood-color="#080"/></filter><svg x="10" y="10" width="30" height="30" filter="url(#g1)"><rect width="10" height="10"/></svg></svg>
<svg style="left:150px;top:10px" width="60" height="60" ><filter id="g2"><feOffset dx="3" dy="4"/></filter><g transform="translate(10 5) scale(2)" filter="url(#g2)"><rect x="2" y="2" width="15" height="15" fill="#000"/></g></svg>
<svg style="left:220px;top:10px" width="60" height="60" ><filter id="g3"><feFlood flood-color="#f80" flood-opacity="0.5" result="f"/><feComposite in="f" in2="SourceAlpha" operator="in"/></filter><defs><symbol id="sy3"><rect x="5" y="5" width="30" height="30" filter="url(#g3)"/></symbol></defs><use href="#sy3" x="10" y="10"/></svg>
<svg style="left:290px;top:10px" width="60" height="60" ><g style="color: #808"><filter id="g4"><feFlood style="flood-color: currentColor"/></filter></g><rect x="10" y="10" width="40" height="40" fill="#e00" filter="url(#g4)"/></svg>
<svg style="left:360px;top:10px" width="60" height="60" ><filter id="g5" color-interpolation-filters="sRGB"><feColorMatrix type="hueRotate" values="120"/></filter><rect x="10" y="10" width="40" height="40" fill="#c40" filter="url(#g5)"/></svg>
<svg style="left:430px;top:10px" width="60" height="60" ><filter id="g6"><feColorMatrix type="luminanceToAlpha"/></filter><rect x="10" y="10" width="40" height="40" fill="#8c4" filter="url(#g6)"/></svg>
<svg style="left:10px;top:80px" width="60" height="60" ><filter id="g7"><feColorMatrix values="0 1 0 0 0  0 0 1 0 0  1 0 0 0 0  0 0 0 0.5 0"/></filter><rect x="10" y="10" width="40" height="40" fill="#c84" filter="url(#g7)"/></svg>
<svg style="left:80px;top:80px" width="60" height="60" ><filter id="g8" color-interpolation-filters="sRGB"><feFlood flood-color="#00f" x="20" y="20" width="30" height="30" result="a"/><feComposite in="SourceGraphic" in2="a" operator="xor" result="x"/><feComposite in="a" in2="x" operator="atop"/></filter><rect x="5" y="5" width="35" height="35" fill="#e00" filter="url(#g8)"/></svg>
<svg style="left:150px;top:80px" width="60" height="60" ><filter id="g9" color-interpolation-filters="sRGB"><feComponentTransfer><feFuncR type="gamma" amplitude="1" exponent="2" offset="0.1"/><feFuncA type="linear" slope="0.5"/></feComponentTransfer></filter><rect x="10" y="10" width="40" height="40" fill="#c84" filter="url(#g9)"/></svg>
<svg style="left:220px;top:80px" width="60" height="60" ><filter id="g10" x="-50%" y="-50%" width="200%" height="200%"><feGaussianBlur in="SourceAlpha" stdDeviation="3" result="b"/><feOffset in="b" dx="6" dy="6" result="o"/><feMerge><feMergeNode in="o"/><feMergeNode in="SourceGraphic"/></feMerge></filter><rect x="10" y="10" width="30" height="30" fill="#0a0" filter="url(#g10)"/></svg>
<svg style="left:290px;top:80px" width="60" height="60" ><filter id="g11"><feFlood flood-color="#00e" flood-opacity="0.25"/></filter><rect x="10" y="10" width="40" height="40" filter="url(#g11)"/></svg>
<svg style="left:360px;top:80px" width="60" height="60" ><filter id="g12" filterUnits="userSpaceOnUse" x="0" y="0" width="100%" height="100%" primitiveUnits="objectBoundingBox"><feFlood flood-color="#00e" x="0.25" y="0.25" width="50%" height="0.5"/></filter><rect x="10" y="10" width="40" height="40" filter="url(#g12)"/></svg>
<svg style="left:430px;top:80px" width="60" height="60" ><filter id="g13"><feFlood flood-color="#00e"/></filter><g filter="url(#g13)"></g><rect x="40" y="40" width="10" height="10" fill="#000"/></svg>
<svg style="left:10px;top:150px" width="60" height="60" ><filter id="g14" width="0"><feFlood flood-color="#00e"/></filter><rect x="10" y="10" width="40" height="40" filter="url(#g14)"/></svg>
<svg style="left:80px;top:150px" width="60" height="60" ><filter id="g15"><feFlood flood-color="#00e"/></filter><line x1="30" y1="10" x2="30" y2="50" stroke="#000" stroke-width="10" filter="url(#g15)"/></svg>
<svg style="left:150px;top:150px" width="60" height="60" ><filter id="g16"><feFlood flood-color="#0a0" result="f"/><feTile in="f"/></filter><rect x="10" y="10" width="40" height="40" fill="#e00" filter="url(#g16)"/></svg>
<svg style="left:220px;top:150px" width="60" height="60" ><filter id="g17"><feFlood flood-color="#840"/></filter><rect x="10" y="10" width="30" height="30" fill="none" filter="url(#g17)"/></svg>
<svg style="left:290px;top:150px" width="60" height="60" ><filter id="g18" color-interpolation-filters="sRGB"><feOffset dx="4.5" dy="0"/></filter><rect x="10" y="10" width="30" height="30" fill="#000" filter="url(#g18)"/></svg>
<svg style="left:360px;top:150px" width="60" height="60" ><rect x="10" y="10" width="40" height="40" fill="#e00" style="filter: url('#g19')"/><defs><filter id="g19"><feColorMatrix type="saturate" values="0.3"/></filter></defs></svg>
<svg style="left:430px;top:150px" width="60" height="60" ><filter id="g20" color-interpolation-filters="sRGB"><feFlood flood-color="#468" flood-opacity="0.6" result="a"/><feBlend in="SourceGraphic" in2="a" mode="lighten"/></filter><rect x="10" y="10" width="40" height="40" fill="#a44" fill-opacity="0.7" filter="url(#g20)"/></svg>
</body>
HTML

# The url() pages' points: (cell, x, y, color).
cat > "$work/check-cells.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 500, 220
pixels = data[len(data) - width * height * 3:]
url = [
    (0, 40, 40, (0, 136, 0)),
    (0, 23, 40, (162, 212, 162)),
    (0, 56, 56, (221, 239, 221)),
    (0, 60, 40, (255, 255, 255)),
    (0, 18, 18, (255, 255, 255)),
    (1, 110, 40, (238, 0, 0)),
    (1, 93, 40, (238, 0, 0)),
    (1, 126, 56, (255, 255, 255)),
    (1, 130, 40, (255, 255, 255)),
    (1, 88, 18, (255, 255, 255)),
    (2, 180, 40, (118, 118, 118)),
    (2, 163, 40, (118, 118, 118)),
    (2, 196, 56, (118, 118, 118)),
    (2, 200, 40, (255, 255, 255)),
    (2, 158, 18, (255, 255, 255)),
    (3, 250, 40, (238, 0, 0)),
    (3, 233, 40, (238, 0, 0)),
    (3, 266, 56, (255, 255, 255)),
    (3, 270, 40, (255, 255, 255)),
    (3, 228, 18, (238, 0, 0)),
    (4, 320, 40, (5, 5, 5)),
    (4, 303, 40, (235, 235, 235)),
    (4, 336, 56, (255, 255, 255)),
    (4, 340, 40, (254, 254, 254)),
    (4, 298, 18, (255, 255, 255)),
    (5, 390, 40, (0, 136, 0)),
    (5, 373, 40, (162, 212, 162)),
    (5, 406, 56, (221, 239, 221)),
    (5, 410, 40, (255, 255, 255)),
    (5, 368, 18, (255, 255, 255)),
    (6, 460, 40, (255, 255, 255)),
    (6, 443, 40, (185, 185, 185)),
    (6, 476, 56, (255, 255, 255)),
    (6, 480, 40, (255, 255, 255)),
    (6, 438, 18, (255, 255, 255)),
    (7, 40, 110, (0, 136, 0)),
    (7, 23, 110, (172, 216, 172)),
    (7, 56, 126, (228, 243, 228)),
    (7, 60, 110, (255, 255, 255)),
    (7, 18, 88, (255, 255, 255)),
    (8, 110, 110, (0, 0, 0)),
    (8, 93, 110, (143, 143, 143)),
    (8, 126, 126, (242, 242, 242)),
    (8, 130, 110, (255, 255, 255)),
    (8, 88, 88, (255, 255, 255)),
    (9, 180, 110, (0, 0, 238)),
    (9, 163, 110, (162, 162, 249)),
    (9, 196, 126, (221, 221, 253)),
    (9, 200, 110, (255, 255, 255)),
    (9, 158, 88, (255, 255, 255)),
    (10, 250, 110, (109, 73, 68)),
    (10, 233, 110, (109, 73, 68)),
    (10, 266, 126, (109, 73, 68)),
    (10, 270, 110, (136, 136, 255)),
    (10, 228, 88, (136, 136, 255)),
    (11, 320, 110, (31, 127, 255)),
    (11, 303, 110, (31, 127, 255)),
    (11, 336, 126, (31, 127, 255)),
    (11, 340, 110, (255, 255, 255)),
    (11, 298, 88, (255, 255, 255)),
    (12, 390, 110, (255, 255, 255)),
    (12, 373, 110, (255, 255, 255)),
    (12, 406, 126, (255, 255, 255)),
    (12, 410, 110, (255, 255, 255)),
    (12, 368, 88, (255, 255, 255)),
    (13, 460, 110, (0, 136, 0)),
    (13, 443, 110, (0, 136, 0)),
    (13, 476, 126, (255, 255, 255)),
    (13, 480, 110, (255, 255, 255)),
    (13, 438, 88, (255, 255, 255)),
    (14, 40, 180, (255, 255, 255)),
    (14, 23, 180, (255, 255, 255)),
    (14, 56, 196, (255, 255, 255)),
    (14, 60, 180, (255, 255, 255)),
    (14, 18, 158, (255, 255, 255)),
    (15, 110, 180, (255, 255, 255)),
    (15, 93, 180, (0, 175, 0)),
    (15, 126, 196, (0, 119, 0)),
    (15, 130, 180, (0, 119, 0)),
    (15, 88, 158, (255, 255, 255)),
    (16, 180, 180, (0, 136, 0)),
    (16, 163, 180, (0, 136, 0)),
    (16, 196, 196, (0, 136, 0)),
    (16, 200, 180, (255, 255, 255)),
    (16, 158, 158, (255, 255, 255)),
    (17, 250, 180, (114, 122, 114)),
    (17, 233, 180, (114, 122, 114)),
    (17, 266, 196, (114, 122, 114)),
    (17, 270, 180, (208, 224, 240)),
    (17, 228, 158, (208, 224, 240)),
    (18, 320, 180, (0, 0, 0)),
    (18, 303, 180, (172, 172, 172)),
    (18, 336, 196, (228, 228, 228)),
    (18, 340, 180, (255, 255, 255)),
    (18, 298, 158, (255, 255, 255)),
    (19, 390, 180, (51, 51, 51)),
    (19, 373, 180, (255, 255, 255)),
    (19, 406, 196, (255, 255, 255)),
    (19, 410, 180, (255, 255, 255)),
    (19, 368, 158, (255, 255, 255)),
    (20, 460, 180, (136, 136, 136)),
    (20, 443, 180, (136, 136, 136)),
    (20, 476, 196, (136, 136, 136)),
    (20, 480, 180, (102, 68, 34)),
    (20, 438, 158, (102, 68, 34)),
]
primitives = [
    (0, 40, 40, (56, 11, 235)),
    (0, 23, 40, (248, 143, 143)),
    (0, 56, 56, (66, 66, 243)),
    (0, 60, 40, (147, 147, 248)),
    (0, 18, 18, (243, 66, 66)),
    (1, 110, 40, (255, 255, 255)),
    (1, 93, 40, (255, 255, 255)),
    (1, 126, 56, (255, 255, 255)),
    (1, 130, 40, (255, 255, 255)),
    (1, 88, 18, (255, 255, 255)),
    (2, 180, 40, (0, 0, 0)),
    (2, 163, 40, (255, 255, 255)),
    (2, 196, 56, (255, 255, 255)),
    (2, 200, 40, (255, 255, 255)),
    (2, 158, 18, (255, 255, 255)),
    (3, 250, 40, (255, 195, 127)),
    (3, 233, 40, (255, 255, 255)),
    (3, 266, 56, (255, 255, 255)),
    (3, 270, 40, (255, 255, 255)),
    (3, 228, 18, (255, 255, 255)),
    (4, 320, 40, (136, 0, 136)),
    (4, 303, 40, (136, 0, 136)),
    (4, 336, 56, (136, 0, 136)),
    (4, 340, 40, (136, 0, 136)),
    (4, 298, 18, (136, 0, 136)),
    (5, 390, 40, (0, 138, 41)),
    (5, 373, 40, (0, 138, 41)),
    (5, 406, 56, (0, 138, 41)),
    (5, 410, 40, (255, 255, 255)),
    (5, 368, 18, (255, 255, 255)),
    (6, 460, 40, (130, 130, 130)),
    (6, 443, 40, (130, 130, 130)),
    (6, 476, 56, (130, 130, 130)),
    (6, 480, 40, (255, 255, 255)),
    (6, 438, 18, (255, 255, 255)),
    (7, 40, 110, (195, 162, 229)),
    (7, 23, 110, (195, 162, 229)),
    (7, 56, 126, (195, 162, 229)),
    (7, 60, 110, (255, 255, 255)),
    (7, 18, 88, (255, 255, 255)),
    (8, 110, 110, (255, 255, 255)),
    (8, 93, 110, (238, 0, 0)),
    (8, 126, 126, (255, 255, 255)),
    (8, 130, 110, (255, 255, 255)),
    (8, 88, 88, (238, 0, 0)),
    (9, 180, 110, (222, 196, 162)),
    (9, 163, 110, (222, 196, 162)),
    (9, 196, 126, (222, 196, 162)),
    (9, 200, 110, (255, 255, 255)),
    (9, 158, 88, (255, 255, 255)),
    (10, 250, 110, (0, 170, 0)),
    (10, 233, 110, (0, 170, 0)),
    (10, 266, 126, (206, 206, 206)),
    (10, 270, 110, (235, 235, 235)),
    (10, 228, 88, (255, 255, 255)),
    (11, 320, 110, (191, 191, 251)),
    (11, 303, 110, (191, 191, 251)),
    (11, 336, 126, (191, 191, 251)),
    (11, 340, 110, (191, 191, 251)),
    (11, 298, 88, (191, 191, 251)),
    (12, 390, 110, (0, 0, 238)),
    (12, 373, 110, (255, 255, 255)),
    (12, 406, 126, (255, 255, 255)),
    (12, 410, 110, (255, 255, 255)),
    (12, 368, 88, (255, 255, 255)),
    (13, 460, 110, (255, 255, 255)),
    (13, 443, 110, (255, 255, 255)),
    (13, 476, 126, (0, 0, 0)),
    (13, 480, 110, (255, 255, 255)),
    (13, 438, 88, (255, 255, 255)),
    (14, 40, 180, (255, 255, 255)),
    (14, 23, 180, (255, 255, 255)),
    (14, 56, 196, (255, 255, 255)),
    (14, 60, 180, (255, 255, 255)),
    (14, 18, 158, (255, 255, 255)),
    (15, 110, 180, (255, 255, 255)),
    (15, 93, 180, (255, 255, 255)),
    (15, 126, 196, (255, 255, 255)),
    (15, 130, 180, (255, 255, 255)),
    (15, 88, 158, (255, 255, 255)),
    (16, 180, 180, (0, 170, 0)),
    (16, 163, 180, (0, 170, 0)),
    (16, 196, 196, (0, 170, 0)),
    (16, 200, 180, (0, 170, 0)),
    (16, 158, 158, (0, 170, 0)),
    (17, 250, 180, (136, 68, 0)),
    (17, 233, 180, (136, 68, 0)),
    (17, 266, 196, (255, 255, 255)),
    (17, 270, 180, (255, 255, 255)),
    (17, 228, 158, (136, 68, 0)),
    (18, 320, 180, (0, 0, 0)),
    (18, 303, 180, (255, 255, 255)),
    (18, 336, 196, (255, 255, 255)),
    (18, 340, 180, (255, 255, 255)),
    (18, 298, 158, (255, 255, 255)),
    (19, 390, 180, (167, 100, 100)),
    (19, 373, 180, (167, 100, 100)),
    (19, 406, 196, (167, 100, 100)),
    (19, 410, 180, (255, 255, 255)),
    (19, 368, 158, (255, 255, 255)),
    (20, 460, 180, (161, 110, 131)),
    (20, 443, 180, (161, 110, 131)),
    (20, 476, 196, (161, 110, 131)),
    (20, 480, 180, (143, 163, 184)),
    (20, 438, 158, (143, 163, 184)),
]

bad = []
for cell, x, y, expect in (url if sys.argv[2] == 'url' else primitives):
    o = (y * width + x) * 3
    got = (pixels[o], pixels[o + 1], pixels[o + 2])
    if any(abs(got[i] - expect[i]) > 6 for i in range(3)):
        bad.append(f'{sys.argv[2]} cell {cell} at {x},{y}: got {got}, expected {expect}')

if bad:
    for line in bad:
        print(line)
    sys.exit(1)
PY

cat > "$work/check.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 500, 150
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * width + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

def close(a, b, tol=6):
    return all(abs(a[i] - b[i]) <= tol for i in range(3))

checks = [
    ('0-blur-centre', 40, 40, (0, 136, 0)),
    ('0-blur-edge-inside', 28, 40, (58, 163, 58)),
    ('0-blur-edge-outside', 22, 40, (179, 219, 179)),
    ('0-blur-corner', 22, 22, (232, 244, 232)),
    ('1-sheet-grayscale', 110, 40, (51, 51, 51)),
    ('2-drop-shadow-shadow', 190, 50, (0, 0, 255)),
    ('2-drop-shadow-shape', 165, 25, (238, 0, 0)),
    ('2-drop-shadow-overlap', 178, 38, (238, 0, 0)),
    ('3-attribute-blur-centre', 250, 40, (0, 0, 238)),
    ('3-attribute-blur-outside', 233, 40, (162, 162, 249)),
    ('4-group-shadow', 333, 53, (0, 0, 0)),
    ('4-group-green', 318, 38, (0, 136, 0)),
    ('4-group-red', 298, 18, (238, 0, 0)),
    ('4-group-beside', 300, 37, (255, 255, 255)),
    ('5-clip-opacity-inside', 375, 40, (152, 152, 152)),
    ('5-clip-opacity-outside', 400, 40, (255, 255, 255)),
    ('6-use-blur-centre', 460, 40, (0, 136, 0)),
    ('6-use-blur-outside', 443, 40, (162, 212, 162)),
    ('7-viewbox-blur-edge', 24, 110, (116, 116, 116)),
    ('7-viewbox-blur-outside', 18, 110, (230, 230, 230)),
    ('8-url-none-draws', 110, 110, (0, 136, 0)),
    ('9-two-functions', 180, 110, (76, 76, 76)),
    ('10-script-change', 250, 110, (51, 51, 51)),
    ('11-image-style-attribute', 320, 110, (17, 17, 17)),
    ('12-image-attribute-centre', 390, 110, (0, 136, 0)),
    ('12-image-attribute-outside', 371, 110, (197, 228, 197)),
]

bad = []
for label, x, y, expect in checks:
    got = at(x, y)
    if not close(got, expect):
        bad.append(f'{label}: got {got}, expected {expect}')

if bad:
    for line in bad:
        print(line)
    sys.exit(1)
PY

cat > "$work/page-style.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 0; } svg { position: absolute; } #flood { flood-color: #f00; } .on #flood { flood-color: #080; }</style>
<body>
<svg width="0" height="0"><filter id="f"><feFlood id="flood"/></filter></svg>
<svg width="60" height="60"><rect x="10" y="10" width="40" height="40" fill="#00f" filter="url(#f)"/></svg>
<script>setTimeout(function () { document.body.className = 'on'; }, 300);</script>
</body>
HTML

/usr/bin/python3 - "$work" <<'PY'
import sys

shadows = ''.join(f'<rect x="{i % 30 * 30}" y="{100 + i // 30 * 30}" width="20" height="20" fill="#080" filter="url(#f)"/>' for i in range(300))
open(sys.argv[1] + '/page-budget.html', 'w').write(
    '<!DOCTYPE html><body style="margin:0"><svg width="1000" height="1000"><filter id="f"><feDropShadow stdDeviation="1"/></filter>'
    + shadows + '<clipPath id="c"><rect width="50" height="50"/></clipPath>'
    '<rect width="90" height="90" fill="#080" clip-path="url(#c)"/></svg>')
open(sys.argv[1] + '/page-merge.html', 'w').write(
    '<!DOCTYPE html><body style="margin:0"><svg width="1000" height="1000"><filter id="f"><feFlood flood-color="#f00"/><feMerge>'
    + '<feMergeNode/>' * 2001 + '</feMerge></filter><rect width="60" height="60" fill="#080"/>'
    '<rect width="1000" height="1000" fill="#080" filter="url(#f)"/></svg>')
PY

# One page's color at 30,30 of a view of 1000 by 1000: green (#080) in each.
cat > "$work/check-green.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
at = len(data) - 1000 * 1000 * 3 + (30 * 1000 + 30) * 3
got = tuple(data[at:at + 3])
if got != (0, 136, 0):
    print(f'got {got}, expected (0, 136, 0)')
    sys.exit(1)
PY

for page in style budget merge; do
	out="$work/$page.ppm"
	if ! timeout 60 "$browser" --render --threads --output="$out" --width=1000 --height=1000 --settle-ms=2000 "$work/page-$page.html" >/dev/null 2>&1; then
		echo "$name: $page render failed"
		status=1
		continue
	fi
	if ! /usr/bin/python3 "$work/check-green.py" "$out"; then
		echo "$name: $page mismatch"
		status=1
	fi
done

for mode in render render-gpu; do
	out="$work/$mode.ppm"
	if ! "$browser" "--$mode" --output="$out" --width=500 --height=150 "$work/page.html" >/dev/null 2>&1; then
		echo "$name: $mode render failed"
		status=1
		continue
	fi
	if ! /usr/bin/python3 "$work/check.py" "$out"; then
		echo "$name: $mode mismatch"
		status=1
	fi
	for page in url primitives; do
		out="$work/$mode-$page.ppm"
		if ! "$browser" "--$mode" --output="$out" --width=500 --height=220 "$work/page-$page.html" >/dev/null 2>&1; then
			echo "$name: $mode $page render failed"
			status=1
			continue
		fi
		if ! /usr/bin/python3 "$work/check-cells.py" "$out" "$page"; then
			echo "$name: $mode $page mismatch"
			status=1
		fi
	done
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
