#!/bin/sh
# The glyphs of a text follow the transform of the box around it on each axis (scaleX, scaleY, rotateY, and a vertical
# text's scale): the ink of one letter is measured in the picture.
# Last line: browser-transform-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-transform-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
browser=${BROWSER:-$(pwd)/build/browser-linux/bin/browser}
work=${1:-$(pwd)/build/tmp/browser-transform-text}
name=browser-transform-text-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" <<'PY'
import subprocess
import sys

browser, work = sys.argv[1:3]
# The declarations of each letter's box, and its ink's size as parts of the plain one's.
cases = [
	('', 1, 1), ('transform:scaleX(.5)', .5, 1), ('transform:scaleY(.5)', 1, .5), ('transform:rotateY(60deg)', .5, 1),
	('transform:matrix(1.5,0,0,1,0,0)', 1.5, 1), ('transform:scale(.5)', .5, .5),
	('transform:scale(.5);writing-mode:vertical-rl;text-orientation:upright', .5, .5),
	# Edge-on, and almost: a card's turn passes here.
	('transform:scaleX(0)', 0, 0), ('transform:rotateY(90deg)', 0, 0), ('transform:rotateY(89.9999deg)', 0, 0),
	('transform:scale(0,1)', 0, 0), ('transform:scaleX(.00001)', 0, 0), ('transform:scale(0)', 0, 0),
	('transform:scale(0) rotate(30deg)', 0, 0), ('transform:rotateY(89.9deg);filter:blur(1px)', 0, 0)
]
page = work + '/page.html'
with open(page, 'w') as f:
	f.write('<!DOCTYPE html><style>body{margin:0}div{position:absolute;left:100px;width:100px;height:100px;font:80px/100px monospace;transform-origin:0 0}</style>')
	for index, (style, _, _) in enumerate(cases):
		f.write('<div style="top:%dpx;%s">W</div>' % (index * 100, style))
bad = 0
for mode in ('--render', '--render-gpu'):
	out = work + '/out.ppm'
	subprocess.run([browser, mode, '--output=' + out, '--width=400', '--height=%d' % (len(cases) * 100), page], timeout=60, check=True)
	data = open(out, 'rb').read()
	pixels = data[-400 * len(cases) * 100 * 3:]
	first = None
	for index, (style, across, down) in enumerate(cases):
		inked = [(at % 400, at // 400) for at in range(400 * 100) if pixels[(index * 40000 + at) * 3] < 128]
		size = [max(p[axis] for p in inked) - min(p[axis] for p in inked) + 1 for axis in (0, 1)] if inked else [0, 0]
		first = first or size
		if abs(size[0] - first[0] * across) > 4 or abs(size[1] - first[1] * down) > 4:
			bad += 1
			print('NG', mode, style, size, 'of', first)
sys.exit(1 if bad else 0)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
