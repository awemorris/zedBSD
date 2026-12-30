#!/bin/sh
# Checks where outside list markers stand: a space's width before the list
# item's border box, whatever padding, border, float, alignment or inner block
# is between that edge and the text, on the right of a right-to-left item, and
# above the item of a vertical line; one the item clips is not shown (CSS
# Lists 3 section 4.1; the places were compared with Chromium's).
# Last line: browser-list-marker-outside-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-outside-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-outside}
name=browser-list-marker-outside-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; width: 400px; font: 20px/30px sans-serif; background: #fff; color: #fff; }
ul { margin: 0; padding: 0 0 0 100px; }
li { height: 30px; padding-left: 40px; }
li::marker { color: #f00; }
.r { padding: 0 100px 0 0; }
.r li { padding: 0 40px 0 0; }
.v { writing-mode: vertical-rl; position: absolute; left: 0; top: 360px; height: 140px; }
.v ul { padding: 60px 0 0; }
.v li { height: auto; width: 30px; padding: 40px 0 0; }
</style>
<ul>
<li style="padding: 0">a
<li>a
<li style="border-left: 20px solid #00f">a
<li>
<li style="text-indent: 30px">a
<li><div style="float: left; width: 20px; height: 10px"></div>a
<li style="text-align: center">a
<li><p style="margin: 0 0 0 10px; padding-left: 10px">a</p>
<li style="margin-left: 30px">a
<li style="overflow: hidden">a
</ul>
<ul class="r" dir="rtl"><li style="padding: 0">a<li>a</ul>
<div class="v"><ul><li>a</ul></div>
HTML

timeout 60 "$browser" --render --output="$work/page.ppm" --width=400 --height=500 "$work/test.html" > "$work/run.txt" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

# The red pixels of each 30-pixel row: the first row's marker (and the first right-to-left one's) is the one the others follow.
if /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
magic, width, height, depth, pixels = data.split(None, 4)[:4] + [data[-400 * 500 * 3:]]
width = int(width)


def reds(left, top, right, bottom):
	found = []
	for y in range(top, bottom):
		for x in range(left, right):
			at = (y * width + x) * 3
			if pixels[at] > 200 and pixels[at + 1] < 120 and pixels[at + 2] < 120:
				found.append((x, y))
	return found


def span(row):
	xs = [x for x, _ in reds(0, row * 30, 400, row * 30 + 30)]
	return (min(xs), max(xs)) if xs else None


failed = 0


def check(label, got, want):
	global failed
	if got != want:
		print('FAIL', label, got, want)
		failed = 1


first = span(0)
if first is None or first[1] >= 100:
	print('FAIL first', first)
	sys.exit(1)
for row, label in enumerate(('padding', 'border', 'empty', 'indent', 'float', 'center', 'inner block'), 1):
	check(label, span(row), first)
check('margin', span(8), (first[0] + 30, first[1] + 30))
check('clipped', span(9), None)
right = span(10)
if right is None or right[0] < 300:
	print('FAIL right-to-left', right)
	failed = 1
check('right-to-left padding', span(11), right)
down = reds(0, 360, 60, 500)
if not down or max(y for _, y in down) >= 420:
	print('FAIL vertical', down[:1], down[-1:])
	failed = 1
sys.exit(failed)
PY
then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
