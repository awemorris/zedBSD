#!/bin/sh
# Checks that a sharp outer box shadow of a box at a fraction of a pixel shows
# only on the side it reaches past (no line along the others).
# Last line: browser-shadow-fraction-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-shadow-fraction-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-shadow-fraction.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-shadow-fraction-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# Ten boxes of 40x20 in each column, 0.0 to 0.9 pixels down: a shadow 2 pixels to the left, and one a pixel below.
{
	echo '<!DOCTYPE html><title>shadow</title><style>body{margin:0;background:#fff}div{position:absolute;width:40px;height:20px}.a{left:20px;box-shadow:-2px 0 0 #f00}.b{left:120px;box-shadow:0 1px 0 #f00}</style>'
	for i in 0 1 2 3 4 5 6 7 8 9; do
		echo "<div class=a style=\"top:$((10 + i * 30)).${i}px\"></div><div class=b style=\"top:$((10 + i * 30)).${i}px\"></div>"
	done
} > "$work/test.html"
timeout 60 "$browser" --render --output="$work/out.ppm" --width=200 --height=320 "$work/test.html" >"$work/out.log" 2>&1 ||
    { cat "$work/out.log"; echo "$name: FAIL (render)"; exit 1; }

# Each shadow is its strip and nothing more.
if /usr/bin/python3 -I - "$work/out.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
head = data.split(None, 4)
width, height = int(head[1]), int(head[2])
pixels = data[-width * height * 3:]
def red(x0, x1, y0, y1):
    return sum(pixels[(y * width + x) * 3:][:3] == b'\xff\x00\x00' for y in range(y0, y1) for x in range(x0, x1))
bad = 0
for index in range(10):
    top = index * 30
    for label, x0, x1, want in (('left', 0, 100, 40), ('below', 100, 200, 40)):
        got = red(x0, x1, top, top + 30 + (index == 9))
        if not (got == want or (label == 'left' and got in (38, 40, 42))):
            print('%s %d: %d red pixels, want %d' % (label, index, got, want))
            bad = 1
sys.exit(bad)
PY
then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
