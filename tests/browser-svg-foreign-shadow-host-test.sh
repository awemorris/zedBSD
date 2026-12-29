#!/bin/sh
# Checks the drop-shadow of a foreignObject that leaves its box: out of an svg
# with overflow: visible, and out of one under a faded group with a shape
# painted over it (whose cover spans what the shadow reaches).
# Last line: browser-svg-foreign-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-foreign-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-foreign-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 0; background: white; } svg { position: absolute; overflow: visible; }
div { background: #f80; }</style>
<svg style="left:10px;top:10px" width="60" height="60">
<foreignObject x="0" y="0" width="60" height="60" style="filter: drop-shadow(15px 15px 0 #00f)"><div style="width:60px;height:60px"></div></foreignObject>
</svg>
<svg style="left:110px;top:10px" width="100" height="100">
<g opacity="0.9"><foreignObject x="10" y="10" width="50" height="50" style="filter: drop-shadow(15px 15px 0 #00f)"><div style="width:50px;height:50px"></div></foreignObject></g>
<rect x="40" y="40" width="10" height="10" fill="#0f0"/>
</svg>
HTML

status=0
for mode in render render-gpu; do
	timeout 60 "$browser" --$mode --settle-ms=300 --width=240 --height=120 --output="$work/$mode.ppm" "$work/page.html" > "$work/$mode.out" 2>&1 || {
		echo "$name: FAIL ($mode)"
		exit 1
	}
	/usr/bin/python3 -I - "$work/$mode.ppm" "$mode" <<'PY' || status=1
import sys

data = open(sys.argv[1], 'rb').read().split(b'\n', 3)
width = int(data[1].split()[0])
failed = 0
# (x, y, colour): the shadow past each foreignObject, the box, and the shape over it.
points = [(80, 80, (0, 0, 255)), (30, 30, (255, 136, 0)), (180, 80, (25, 25, 255)), (175, 45, (25, 25, 255)), (130, 30, None), (155, 55, (0, 255, 0))]
for x, y, want in points:
    at = (y * width + x) * 3
    colour = tuple(data[3][at:at + 3])
    if want is None:
        continue
    if any(abs(a - b) > 2 for a, b in zip(colour, want)):
        print('%s %d,%d: %r, not %r' % (sys.argv[2], x, y, colour, want))
        failed = 1
sys.exit(failed)
PY
done
[ $status -eq 0 ] || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
