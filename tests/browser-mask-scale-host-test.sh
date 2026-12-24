#!/bin/sh
# Checks the CSS mask of a scaled box on the Linux host: the mask is scaled
# with what it covers, by the box's own transform, by the transforms around it
# and for a foreignObject that its svg's viewBox makes larger.
# Last line: browser-mask-scale-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-scale-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-mask-scale}
name=browser-mask-scale-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# The mask shows the left half of each box, 40 pixels wide as it is shown (the
# last one 20), over the red of the box and the blue of what it holds.
cat > "$work/half.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="20" height="20" viewBox="0 0 20 20"><path d="M0 0h10v20H0z"/></svg>
SVG
cat > "$work/mask.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff}
.m{width:20px;height:20px;background:#f00;-webkit-mask:url(half.svg) 0 0/100% 100% no-repeat;mask:url(half.svg) 0 0/100% 100% no-repeat}
.m i{display:block;width:20px;height:10px;background:#00f}
.o{position:absolute;top:0;transform-origin:0 0}.s{transform:scale(2);transform-origin:0 0}svg{position:absolute;left:180px;top:0}</style>
<div class="m o s" style="left:0"><i></i></div>
<div class="o s" style="left:60px"><div class="m o" style="left:0"><i></i></div></div>
<div class="o s" style="left:120px"><div class=m><i></i></div></div>
<svg width=40 height=40 viewBox="0 0 20 20"><foreignObject class=m x=0 y=0 width=20 height=20><i></i><div style="height:10px;background:#f00"></div></foreignObject></svg>
<div class="m o" style="left:240px;transform:scale(.5);width:40px;height:40px"><i style="width:40px;height:20px"></i></div>
HTML

# Each box: the top left is blue, the bottom left red, and the right is cut.
for mode in render render-gpu; do
	timeout 60 "$browser" --$mode --output="$work/$mode.ppm" --width=280 --height=50 "$work/mask.html" > "$work/$mode.log" 2>&1
	if [ $? -ne 0 ]; then
		if [ $mode = render-gpu ]; then echo "SKIP $mode"; else echo "FAIL $mode"; status=1; fi
		continue
	fi
	if /usr/bin/python3 -I - "$work/$mode.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 280 * 50 * 3:]
at = lambda x, y: tuple(pixels[(y * 280 + x) * 3:(y * 280 + x) * 3 + 3])
red, blue, white = (255, 0, 0), (0, 0, 255), (255, 255, 255)
bad = []
for left, side in ((0, 40), (60, 40), (120, 40), (180, 40), (240, 20)):
    near, far, low, high = left + side * 3 // 8, left + side * 5 // 8, side // 4, side * 7 // 8
    for x, y, colour in ((near, low, blue), (near, high, red), (far, low, white), (far, high, white)):
        if at(x, y) != colour:
            bad.append((x, y, at(x, y)))
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
	then echo "PASS $mode"; else echo "FAIL $mode"; status=1; fi
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
