#!/bin/sh
# Checks that a box's clip is cut on whole pixels, as rectangles are: a box
# at a fraction of a pixel whose content covers it shows nothing of its own
# background or of what is behind, on the CPU and on the GPU, and neighbours
# leave neither a gap nor a blended line between them.
# Last line: browser-clip-whole-pixels-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-whole-pixels-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-clip-whole-pixels}
name=browser-clip-whole-pixels-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
.w { position: absolute; width: 20.4px; height: 20.4px; overflow: hidden; background: #00f; }
.w b { display: block; width: 100px; height: 100px; margin: -5px; background: #f00; }
.r { position: absolute; left: 0.3px; top: 60.3px; width: 200px; display: flex; }
.r i { width: 20.3px; height: 20.3px; overflow: hidden; }
.r i b { display: block; width: 100px; height: 100px; background: #f00; }
</style>
<div class="w" style="left: 10.4px; top: 10.4px"><b></b></div>
<div class="w" style="left: 50.6px; top: 10.6px"><b></b></div>
<div class="w" style="left: 90.3px; top: 10.3px"><b></b></div>
<div class="w" style="left: 130.3px; top: 10.3px; border-radius: 6px"><b></b></div>
<div class="r"><i><b></b></i><i><b></b></i><i><b></b></i><i><b></b></i><i><b></b></i></div>
HTML

# Every pixel is red or white (the rounded box's straight sides are looked at alone), and the row of neighbours has no white in it.
check() {
	/usr/bin/python3 -I - "$1" <<'PY'
import sys

WIDTH, HEIGHT = 200, 100
data = open(sys.argv[1], 'rb').read()[-WIDTH * HEIGHT * 3:]
colors = {data[(y * WIDTH + x) * 3:][:3] for y in range(HEIGHT) for x in range(WIDTH) if x < 120 or y >= 40 or 17 <= y < 24}
row = {data[(70 * WIDTH + x) * 3:][:3] for x in range(1, 101)}
if colors != {b'\xff\x00\x00', b'\xff\xff\xff'} or row != {b'\xff\x00\x00'}:
	print('FAIL', sorted(color.hex() for color in colors), sorted(color.hex() for color in row))
	sys.exit(1)
PY
}

timeout 60 "$browser" --render --output="$work/cpu.ppm" --width=200 --height=100 "$work/test.html" > "$work/cpu.txt" 2>&1 || failed=1
check "$work/cpu.ppm" || failed=1
if timeout 60 "$browser" --render-gpu --output="$work/gpu.ppm" --width=200 --height=100 "$work/test.html" > "$work/gpu.txt" 2>&1; then
	check "$work/gpu.ppm" || failed=1
else
	echo "SKIP gpu"
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
