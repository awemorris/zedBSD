#!/bin/sh
# The picture of a box seen in perspective: a plain box turned about an axis is drawn as the trapezoid its four corners make,
# with the CPU and with the GPU, and what is behind the viewer is not drawn.
# Last line: browser-perspective-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-perspective-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
browser=${BROWSER:-$(pwd)/build/browser-linux/bin/browser}
work=${1:-$(pwd)/build/tmp/browser-perspective-paint}
name=browser-perspective-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" <<'PY'
import math
import subprocess
import sys

browser, work = sys.argv[1:3]
WIDTH = 400
SIDE = 200
# Each case: the parent's distance, the box's transform, the axis and the angle it is, and what is around the box's inside.
cases = [
	(400, 'rotateY(50deg)', 'y', 50, ''), (400, 'rotateX(50deg)', 'x', 50, ''), (150, 'rotateY(-60deg)', 'y', -60, ''),
	(None, 'perspective(400px) rotateY(50deg)', 'y', 50, ''), (400, 'rotateY(50deg)', 'y', 50, 'transform:scale(.5)'),
	# Its near edge is behind the viewer: the box reaches out of the picture on that side.
	(80, 'rotateY(80deg)', 'y', 80, '')
]


# Where the box's middle square's point (from its middle, before the turn) is seen, or None from behind the viewer.
def seen(x, y, distance, axis, angle):
	turn = math.radians(angle)
	if axis == 'y':
		x, z = x * math.cos(turn), -x * math.sin(turn)
	else:
		y, z = y * math.cos(turn), y * math.sin(turn)
	w = 1 - z / distance
	return (x / w, y / w) if w > 0.05 else None


bad = 0
for index, (distance, turn, axis, angle, around) in enumerate(cases):
	page = '%s/case%d.html' % (work, index)
	with open(page, 'w') as f:
		f.write('<!DOCTYPE html><style>body{margin:0;overflow:hidden}.o{position:absolute;left:100px;top:100px;width:200px;height:200px}'
			'.i{width:200px;height:200px;background:#f00}b{position:absolute;left:50px;top:50px;width:100px;height:100px;background:#00f}</style>'
			'<div style="%s"><div class=o style="%s"><div class=i style="transform:%s"><b></b></div></div></div>' %
			('position:absolute;left:0;top:0;width:400px;height:400px;' + around, 'perspective:%dpx' % distance if distance else '', turn))
	scale = .5 if around else 1
	for mode in ('--render', '--render-gpu'):
		out = work + '/out.ppm'
		subprocess.run([browser, mode, '--output=' + out, '--width=400', '--height=400', page], timeout=60, check=True)
		data = open(out, 'rb').read()
		pixels = data[-WIDTH * WIDTH * 3:]
		wrong = 0
		points = 0
		# Points of the box, off its edges: red in the ring, blue in the middle square, white outside.
		for x in range(-116, 117, 8):
			for y in range(-116, 117, 8):
				place = seen(x, y, distance or 400, axis, angle)
				if place is None:
					continue
				column = int(200 + place[0] * scale)
				row = int(200 + place[1] * scale)
				if not (2 <= column < WIDTH - 2 and 2 <= row < WIDTH - 2):
					continue
				inside = max(abs(x), abs(y))
				want = (0, 0, 255) if inside < 50 else (255, 0, 0) if inside < 100 else (255, 255, 255)
				# Within two pixels, as a thin side's points are close together.
				near = [tuple(pixels[((row + j) * WIDTH + column + i) * 3:][:3]) for i in (-2, 0, 2) for j in (-2, 0, 2)]
				points += 1
				if not any(max(abs(p - q) for p, q in zip(pixel, want)) < 40 for pixel in near):
					wrong += 1
		if wrong or points < 40:
			bad += 1
			print('NG', mode, turn, around, 'wrong %d of %d points' % (wrong, points))
sys.exit(1 if bad else 0)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
