#!/bin/sh
# Checks the resize grip that is drawn at a corner of a box that can be resized: two slanted lines of dots of one CSS
# pixel inside the padding box, on the right (on the left for direction rtl), and none for resize none or for a box that
# does not scroll.  The pixels are read from a rendered picture, at zoom 1 and 2.
# Last line: browser-resize-grip-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-resize-grip-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-resize-grip-paint}
name=browser-resize-grip-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Boxes of 150 by 60 with a border of 1, 100 apart; the last one is zoomed by 2.
cat > "$work/test.html" <<'HTML'
<!doctype html>
<style>
body { margin: 0; background: #fff; }
textarea, div { position: absolute; left: 10px; box-sizing: border-box; margin: 0; width: 150px; height: 60px; border: 1px solid #000; padding: 0; }
div { overflow: auto; resize: both; }
</style>
<textarea style="top:10px"></textarea>
<textarea style="top:110px;resize:none"></textarea>
<div style="top:210px"></div>
<textarea style="top:310px;direction:rtl"></textarea>
<div style="top:410px;overflow:visible"></div>
<div style="top:510px;box-sizing:content-box;padding:5px;width:150px;height:60px;resize:vertical"></div>
<textarea style="zoom:2;left:0;top:320px;margin-left:140px"></textarea>
HTML

timeout 60 "$browser" --render --output="$work/picture.ppm" --width=600 --height=800 "$work/test.html" > /dev/null 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/picture.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = (int(field) for field in data.split(None, 4)[1:3])
pixels = data[-width * height * 3:]
failed = 0
grey = b'\x66\x66\x66'

# The dots by column and row from 1 at the corner: the long line, then the short one.
DOTS = [(3, 9), (4, 8), (5, 7), (6, 6), (7, 5), (8, 4), (9, 3), (3, 5), (4, 4), (5, 3)]

def check(label, right, bottom, scale, left=None, none=False):
	"""The grey pixels of the corner: inside the edge right (or left for a grip on the left) and bottom of the padding box."""
	global failed
	side = 14 * scale
	x0 = left if left is not None else right - side
	got = {(x, y) for x in range(x0, x0 + side) for y in range(bottom - side, bottom)
	    if pixels[(y * width + x) * 3:(y * width + x) * 3 + 3] == grey}
	want = set()
	if not none:
		for column, row in DOTS:
			for i in range(scale):
				for j in range(scale):
					x = left + (column - 1) * scale + i if left is not None else right - column * scale + i
					want.add((x, bottom - row * scale + j))
	ok = got == want
	print(('PASS ' if ok else 'FAIL ') + label + ('' if ok else f': {sorted(got)[:6]} not {sorted(want)[:6]}'))
	if not ok:
		failed = 1

check('textarea', 159, 69, 1)
check('resize-none', 159, 169, 1, none=True)
check('scroller', 159, 269, 1)
check('right-to-left', 0, 369, 1, left=11)
check('visible-overflow', 159, 469, 1, none=True)
check('content-box', 171, 581, 1)
check('zoomed', 578, 758, 2)
sys.exit(failed)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
