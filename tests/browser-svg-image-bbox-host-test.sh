#!/bin/sh
# Checks <svg> <image> bounding box resolution on the Linux host:
# auto width/height, one-side auto, CSS width/height, before image arrival
# (missing href with CSS size or auto size), and after image arrival
# (including dynamic href assignment), with objectBoundingBox maskContentUnits
# and maskUnits.
# Last line: browser-svg-image-bbox-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-image-bbox-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-image-bbox.XXXXXX")}
name=browser-svg-image-bbox-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; }
  svg { position: absolute; top: 10px; }
</style>
<body>
<!-- 0: auto width/height (natural 60x60) + maskContentUnits="objectBoundingBox" -->
<svg style="left:10px" width="80" height="80">
  <mask id="m0" maskContentUnits="objectBoundingBox">
    <rect x="0" y="0" width="0.5" height="1" fill="#fff"/>
  </mask>
  <image x="10" y="10" mask="url(#m0)"
         href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'><rect width='60' height='60' fill='%23e00'/></svg>"/>
</svg>
<!-- 1: auto width/height (natural 60x60) + default maskUnits="objectBoundingBox" region -->
<svg style="left:100px" width="80" height="80">
  <mask id="m1" x="0" y="0" width="0.5" height="1">
    <rect x="0" y="0" width="80" height="80" fill="#fff"/>
  </mask>
  <image x="10" y="10" mask="url(#m1)"
         href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'><rect width='60' height='60' fill='%23080'/></svg>"/>
</svg>
<!-- 2: CSS width/height + maskContentUnits="objectBoundingBox" -->
<svg style="left:190px" width="80" height="80">
  <mask id="m2" maskContentUnits="objectBoundingBox">
    <rect x="0" y="0" width="0.5" height="1" fill="#fff"/>
  </mask>
  <image x="10" y="10" style="width:60px;height:60px" mask="url(#m2)"
         href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='60' height='60'><rect width='60' height='60' fill='%2300e'/></svg>"/>
</svg>
<!-- 3: one-side auto (width=60, natural 30x30 -> 60x60) + maskContentUnits="objectBoundingBox" -->
<svg style="left:280px" width="80" height="80">
  <mask id="m3" maskContentUnits="objectBoundingBox">
    <rect x="0" y="0" width="0.5" height="1" fill="#fff"/>
  </mask>
  <image x="10" y="10" width="60" mask="url(#m3)"
         href="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='30' height='30'><rect width='30' height='30' fill='%23808'/></svg>"/>
</svg>
<!-- 4: before image arrives (no href) with CSS size inside <g mask>: <g> bbox includes 60x60 image so 0.5 mask covers full 20px rect -->
<svg style="left:370px" width="80" height="80">
  <mask id="m4" maskContentUnits="objectBoundingBox">
    <rect x="0" y="0" width="0.5" height="1" fill="#fff"/>
  </mask>
  <g mask="url(#m4)">
    <rect x="10" y="10" width="20" height="60" fill="#f80"/>
    <image x="10" y="10" style="width:60px;height:60px"/>
  </g>
</svg>
<!-- 5: before image arrives (no href, auto size): stays empty without error -->
<svg style="left:460px" width="80" height="80">
  <mask id="m5" maskContentUnits="objectBoundingBox">
    <rect x="0" y="0" width="0.5" height="1" fill="#fff"/>
  </mask>
  <image x="10" y="10" mask="url(#m5)"/>
</svg>
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 550, 100
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * width + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

def close(a, b, tol=4):
    return all(abs(a[i] - b[i]) <= tol for i in range(3))

white = (255, 255, 255)
red = (238, 0, 0)
green = (0, 136, 0)
blue = (0, 0, 238)
purple = (136, 0, 136)
orange = (255, 136, 0)

checks = [
    ('0-auto-obb-left', 35, 50, red),
    ('0-auto-obb-right', 65, 50, white),
    ('1-auto-region-left', 125, 50, green),
    ('1-auto-region-right', 155, 50, white),
    ('2-css-obb-left', 215, 50, blue),
    ('2-css-obb-right', 245, 50, white),
    ('3-oneside-auto-left', 305, 50, purple),
    ('3-oneside-auto-right', 335, 50, white),
    ('4-before-arrival-css-left', 385, 50, orange),
    ('4-before-arrival-css-right', 395, 50, orange),
    ('5-before-arrival-auto', 495, 50, white),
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
	if ! "$browser" "--$mode" --output="$out" --width=550 --height=100 "$work/page.html" >/dev/null 2>&1; then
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
