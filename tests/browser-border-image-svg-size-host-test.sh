#!/bin/sh
# Checks a border-image whose SVG source has no size of its own: with neither
# size nor ratio, or one side, the missing sides are the border image area's,
# and with only a viewBox's ratio the picture fits the area (CSS Images 3's
# default sizing), as Chromium draws them.
# Last line: browser-border-image-svg-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-border-image-svg-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-border-image-svg-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/none.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg"><rect width="40" height="40" fill="red"/><rect x="120" y="120" width="40" height="40" fill="blue"/><rect x="70" y="0" width="20" height="40" fill="lime"/></svg>
SVG
cat > "$work/wide.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="80"><rect width="40" height="40" fill="red"/><rect x="40" y="120" width="40" height="40" fill="blue"/></svg>
SVG
cat > "$work/view.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 40 20"><rect width="10" height="10" fill="red"/><rect x="30" y="10" width="10" height="10" fill="blue"/></svg>
SVG

# Three boxes of 100 pixels with borders of 30, so an area of 160 each.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><style>body { margin: 0; background: white; } div { position: absolute; top: 0; width: 100px; height: 100px;
border: 30px solid transparent; border-image-slice: 40; }</style>
<div style="left:0;border-image-source:url(none.svg)"></div>
<div style="left:200px;border-image-source:url(wide.svg)"></div>
<div style="left:400px;border-image-source:url(view.svg)"></div>
HTML

timeout 30 "$browser" --render --settle-ms=500 --width=600 --height=160 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
white, red, blue, lime = (255, 255, 255), (255, 0, 0), (0, 0, 255), (0, 255, 0)
points = [(5, 5, red), (25, 25, red), (80, 15, lime), (50, 15, white), (135, 135, blue), (155, 155, blue), (80, 80, white),
          (205, 5, red), (225, 25, red), (335, 135, blue), (355, 155, blue), (280, 80, white),
          (405, 5, red), (425, 25, red), (535, 135, blue), (555, 155, blue), (480, 80, white), (480, 15, white)]
for x, y, want in points:
    at = (y * width + x) * 3
    colour = tuple(data[3][at:at + 3])
    if colour != want:
        print('%d,%d: %r, not %r' % (x, y, colour, want))
        failed = 1
sys.exit(failed)
PY
echo "$name: PASS"
