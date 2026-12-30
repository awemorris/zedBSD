#!/bin/sh
# Checks the lines between columns (column-rule): one in the middle of each gap
# with content at both sides, as long as the columns between the boxes that
# span them, in the rule's width, style and color (CSS Multi-column Layout 1
# section 4).
# Last line: browser-column-rule-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-column-rule-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-column-rule}
name=browser-column-rule-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Three columns of 80 with gaps of 30: the rules, 4 wide, stand at 93 and 203.
cat > "$work/test.html" <<'HTML'
<!doctype html>
<style>
body { margin: 0; background: #fff; }
.c { position: absolute; left: 0; width: 300px; column-count: 3; column-gap: 30px; column-rule: 4px solid #f00; }
p { margin: 0; height: 20px; break-inside: avoid; }
.s { column-span: all; height: 10px; }
</style>
<div class=c style="top:0"><p></p><p></p><p></p></div>
<div class=c style="top:50px"><p></p><p></p></div>
<div class=c style="top:100px"><p></p></div>
<div class=c style="top:150px"><p></p><p></p><p></p><div class=s></div><p></p><p></p></div>
<div class=c style="top:220px" dir=rtl><p></p><p></p></div>
<div class=c style="top:270px;column-rule-style:none"><p></p><p></p><p></p></div>
<div class=c style="top:320px;column-rule:6px double #f00"><p></p><p></p><p></p></div>
<div class=c style="top:370px;column-rule-style:hidden"><p></p><p></p><p></p></div>
HTML

timeout 60 "$browser" --render --output="$work/picture.ppm" --width=320 --height=420 "$work/test.html" > /dev/null 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/picture.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = (int(field) for field in data.split(None, 4)[1:3])
pixels = data[-width * height * 3:]
failed = 0

def runs(y):
	"""The runs of red along a row, as first and past the last."""
	red = [pixels[(y * width + x) * 3:(y * width + x) * 3 + 3] == b'\xff\0\0' for x in range(width)] + [False]
	edges = [x for x in range(width + 1) if red[x] != (x > 0 and red[x - 1])]
	return list(zip(edges[::2], edges[1::2]))

def check(label, y, want):
	global failed
	got = runs(y)
	print(('PASS ' if got == want else 'FAIL ') + label + ('' if got == want else f': {got}, not {want}'))
	if got != want:
		failed = 1

both = [(93, 97), (203, 207)]
check('three-top', 0, both)
check('three-bottom', 19, both)
check('three-below', 20, [])
check('two', 60, [(93, 97)])
check('one', 110, [])
check('above-span', 169, both)
check('in-span', 175, [])
check('below-span', 180, [(93, 97)])
check('rtl', 230, [(203, 207)])
check('none', 280, [])
check('double', 330, [(92, 94), (96, 98), (202, 204), (206, 208)])
check('hidden', 380, [])
sys.exit(failed)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
