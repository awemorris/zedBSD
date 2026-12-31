#!/bin/sh
# Checks empty-cells: hide: an empty cell of a table with separate borders (no box, and no text but white space that
# collapses) draws no background and no border, and keeps its size; a cell with a space that is kept, a picture, or a
# table with collapsed borders still draws them.  The colors are read from a rendered picture.
# Last line: browser-empty-cells-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-empty-cells-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-empty-cells-paint}
name=browser-empty-cells-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# One table of one cell at each height of 60 pixels; the cell is 40 by 30 inside red borders of 4, on blue.
cat > "$work/test.html" <<'HTML'
<!doctype html>
<style>
body { margin: 0; background: #fff; }
table { position: absolute; left: 0; border-spacing: 0; empty-cells: hide; }
td { width: 40px; height: 30px; padding: 0; border: 4px solid #f00; background: #00f; }
</style>
<table style="top:0"><tr><td></td></tr></table>
<table style="top:60px"><tr><td>   
	</td></tr></table>
<table style="top:120px"><tr><td>&nbsp;</td></tr></table>
<table style="top:180px"><tr><td><img alt="" width=10 height=10 src="data:image/svg+xml,&lt;svg xmlns='http://www.w3.org/2000/svg' width='10' height='10'/&gt;"></td></tr></table>
<table style="top:240px;border-collapse:collapse"><tr><td></td></tr></table>
<table style="top:300px;empty-cells:show"><tr><td></td></tr></table>
<table style="top:360px"><tr><td style="white-space:pre">  </td></tr></table>
<table style="top:420px"><tr><td style="empty-cells:show"></td></tr></table>
HTML

timeout 60 "$browser" --render --output="$work/picture.ppm" --width=100 --height=480 "$work/test.html" > /dev/null 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/picture.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = (int(field) for field in data.split(None, 4)[1:3])
pixels = data[-width * height * 3:]
failed = 0

def color(x, y):
	return pixels[(y * width + x) * 3:(y * width + x) * 3 + 3]

def check(label, top, painted):
	"""The colors of the left border and of the ground, clear of any picture, of the cell that starts at a top."""
	global failed
	border = color(1, top + 20)
	ground = color(30, top + 8)
	want = (b'\xff\0\0', b'\0\0\xff') if painted else (b'\xff\xff\xff', b'\xff\xff\xff')
	ok = (border, ground) == want
	print(('PASS ' if ok else 'FAIL ') + label + ('' if ok else f': {border.hex()} {ground.hex()}'))
	if not ok:
		failed = 1

check('empty', 0, False)
check('white-space-only', 60, False)
check('no-break-space', 120, True)
check('picture', 180, True)
check('collapsed-borders', 240, True)
check('show', 300, True)
check('kept-spaces', 360, True)
check('cell-shows', 420, True)
sys.exit(failed)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
