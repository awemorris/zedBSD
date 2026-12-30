#!/bin/sh
# Checks that an outside list marker stands past the edge of the list item's
# border box: the item's padding and border, the margins and padding of the block
# that holds the first line, the text's alignment and its indent do not move it
# (CSS Lists 3 section 3.1).
# Last line: browser-list-marker-item-edge-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-item-edge-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-item-edge}
name=browser-list-marker-item-edge-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; font: 16px/20px sans-serif; width: 300px; }
ol { margin: 0; padding: 0 50px; }
p { margin: 0; }
</style>
<ol start="10"><li>plain</li><li style="padding-left:10px">pad</li><li style="border:4px solid">border</li>
<li style="text-align:center">center</li><li style="text-align:right">right</li><li style="text-indent:20px">indent</li>
<li><p style="margin-left:20px">inner</p></li><li><p style="padding:0 9px;border:2px solid">inner</p></li>
<li style="padding:5px"><table><tr><td>cell</td></tr></table></li><li style="margin-left:20px">moved</li></ol>
<ol start="30" dir="rtl"><li>plain</li><li style="padding-right:10px">pad</li><li style="border:4px solid">border</li>
<li><p style="margin-right:20px">inner</p></li><li style="text-align:center">center</li></ol>
<div><div style="float:left;width:60px;height:40px"></div><ol start="50"><li>float</li><li style="padding-left:10px">float</li></ol></div>
<ol start="70" style="writing-mode:vertical-rl;height:120px;padding:40px 0"><li>plain</li><li style="padding-top:10px">pad</li></ol>
HTML

timeout 60 "$browser" --dump=paint --width=350 --height=700 "$work/test.html" > "$work/paint.txt" 2>&1 || {
	echo "$name: FAIL (dump)"
	exit 1
}

/usr/bin/python3 - "$work/paint.txt" <<'PY'
import re
import sys

# The place of each marker, by its number.
marks = {}
for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
	m = re.match(r'^text ([-\d.]+) ([-\d.]+) .*"\.?(\d\d)\.?"', line.strip())
	if m:
		marks[int(m.group(3))] = (float(m.group(1)), float(m.group(2)))

failed = 0
def check(label, number, base, axis, moved):
	global failed
	ok = number in marks and base in marks and abs(marks[number][axis] - marks[base][axis] - moved) < 0.1
	print(('PASS ' if ok else 'FAIL ') + label + ('' if ok else f': {marks.get(number)} from {marks.get(base)}'))
	if not ok:
		failed = 1

for number, label in enumerate(('padding', 'border', 'center', 'right', 'indent', 'inner-margin', 'inner-border', 'no-line'), 11):
	check(label, number, 10, 0, 0)
check('margin', 19, 10, 0, 20)
for number, label in enumerate(('rtl-padding', 'rtl-border', 'rtl-inner-margin', 'rtl-center'), 31):
	check(label, number, 30, 0, 0)
check('float', 50, 10, 0, 10)
check('float-padding', 51, 50, 0, -10)
check('vertical-padding', 71, 70, 1, 0)
sys.exit(failed)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
