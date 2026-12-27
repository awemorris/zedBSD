#!/bin/sh
# Checks the filter of an SVG element on the Linux host: the CSS filter
# functions from a style attribute, a style sheet, the filter attribute and a
# script's change, on a shape, a group, a <use> and an SVG image, with a clip
# path and an opacity, in a scaled viewBox, and a url() that names nothing.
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
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
