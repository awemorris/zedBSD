#!/bin/sh
# The picture of a cube of preserve-3d: six faces of their own colors, the whole turned by the parent, are drawn so that
# at each point the face nearest the viewer shows, with the CPU and with the GPU; a face turned by a nested element or by
# an animation in the middle of its run is placed and ordered the same way.
# Last line: browser-preserve-3d-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-preserve-3d-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
browser=${BROWSER:-$(pwd)/build/browser-linux/bin/browser}
work=${1:-$(pwd)/build/tmp/browser-preserve-3d-paint}
name=browser-preserve-3d-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" <<'PY'
import math
import subprocess
import sys

browser, work = sys.argv[1:3]
WIDTH = 400
DISTANCE = 400.0
HALF = 50.0
# Each face: its transform about the cube's middle (before the move toward the viewer) and its color.
FACES = [('', (255, 0, 0)), ('rotateY(180deg)', (0, 255, 0)), ('rotateY(90deg)', (0, 0, 255)),
	('rotateY(-90deg)', (255, 255, 0)), ('rotateX(90deg)', (0, 255, 255)), ('rotateX(-90deg)', (255, 0, 255))]


def turn(name, angle):
	c, s = math.cos(math.radians(angle)), math.sin(math.radians(angle))
	if name == 'rotateX':
		return [[1, 0, 0], [0, c, -s], [0, s, c]]
	if name == 'rotateY':
		return [[c, 0, s], [0, 1, 0], [-s, 0, c]]
	return [[c, -s, 0], [s, c, 0], [0, 0, 1]]


def multiply(a, b):
	return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]


def matrix(text):
	m = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]
	for part in text.split():
		name, angle = part[:-4].split('(')
		m = multiply(m, turn(name, float(angle)))
	return m


def apply(m, p):
	return [sum(m[i][k] * p[k] for k in range(3)) for i in range(3)]


# Where a face's corners and its normal go for the parents' matrix (the middle of the cube being the origin).
def placed(m, face):
	all_of = multiply(m, matrix(face))
	corners = [apply(all_of, [x, y, HALF]) for x, y in ((-HALF, -HALF), (HALF, -HALF), (HALF, HALF), (-HALF, HALF))]
	return corners, apply(all_of, [0, 0, 1])


def seen(p):
	w = 1 - p[2] / DISTANCE
	return (p[0] / w, p[1] / w)


def inside(quad, point):
	sides = []
	for i in range(4):
		(ax, ay), (bx, by) = quad[i], quad[(i + 1) % 4]
		length = math.hypot(bx - ax, by - ay)
		if length > 0.01:
			sides.append(((bx - ax) * (point[1] - ay) - (by - ay) * (point[0] - ax)) / length)
	return sides


# The color the point of the screen (from the middle of the cube) shows, or None near an edge.
def wanted(m, point):
	best = None
	color = (255, 255, 255)
	for face, shade in FACES:
		corners, normal = placed(m, face)
		quad = [seen(c) for c in corners]
		area = sum(quad[i][0] * quad[(i + 1) % 4][1] - quad[(i + 1) % 4][0] * quad[i][1] for i in range(4))
		sides = inside(quad, point)
		# A face seen edge on shows nothing.
		if abs(area) < 200:
			if min((abs(s) for s in sides), default=9) < 3:
				return None
			continue
		if area < 0:
			sides = [-s for s in sides]
		if min(sides) < -2.5:
			continue
		if min(sides) < 2.5:
			return None
		# The ray from the eye through the point meets the face's plane at t times the way to the screen.
		eye = (0.0, 0.0, DISTANCE)
		ray = (point[0], point[1], -DISTANCE)
		down = sum(n * r for n, r in zip(normal, ray))
		t = sum(n * (c - e) for n, c, e in zip(normal, corners[0], eye)) / down
		if best is None or t < best:
			best = t
			color = shade
	return color


def page(parent, middle, animated):
	faces = ''.join('<div style="transform:%s translateZ(50px);background:rgb(%d,%d,%d)"></div>' % ((face,) + color) for face, color in FACES)
	turned = 'transform:%s' % parent
	if animated:
		turned = 'animation:spin 10s linear -%ss paused' % animated
	if middle:
		faces = '<div class=c style="position:absolute;left:0;top:0;transform:%s">%s</div>' % (middle, faces)
	return ('<!DOCTYPE html><style>body{margin:0;overflow:hidden}.p{position:absolute;left:150px;top:150px;width:100px;height:100px;'
		'perspective:400px}.c{position:relative;width:100px;height:100px;transform-style:preserve-3d}'
		'.c>div:not(.c){position:absolute;left:0;top:0;width:100px;height:100px}'
		'@keyframes spin{from{transform:rotateY(0deg)}to{transform:rotateY(360deg)}}</style>'
		'<div class=p><div class=c style="%s">%s</div></div>' % (turned, faces))


# The parents' turn, the turn of an element between, the animation's time into its run, and the turn that is seen.
cases = [
	('rotateY(0deg)', '', 0, 'rotateY(0deg)'), ('rotateY(45deg)', '', 0, 'rotateY(45deg)'),
	('rotateY(90deg)', '', 0, 'rotateY(90deg)'), ('rotateY(180deg)', '', 0, 'rotateY(180deg)'),
	('rotateX(-25deg) rotateY(35deg)', '', 0, 'rotateX(-25deg) rotateY(35deg)'),
	('rotateX(60deg) rotateY(20deg) rotateZ(30deg)', '', 0, 'rotateX(60deg) rotateY(20deg) rotateZ(30deg)'),
	('rotateX(-20deg)', 'rotateY(40deg)', 0, 'rotateX(-20deg) rotateY(40deg)'),
	('', '', '1.25', 'rotateY(45deg)'), ('', '', '6.25', 'rotateY(225deg)')
]

bad = 0
for index, (parent, middle, animated, shown) in enumerate(cases):
	path = '%s/case%d.html' % (work, index)
	with open(path, 'w') as f:
		f.write(page(parent, middle, animated))
	m = matrix(shown)
	for mode in ('--render', '--render-gpu'):
		out = work + '/out.ppm'
		subprocess.run([browser, mode, '--output=' + out, '--width=400', '--height=400', path], timeout=60, check=True)
		pixels = open(out, 'rb').read()[-WIDTH * WIDTH * 3:]
		wrong = 0
		points = 0
		for x in range(-90, 91, 6):
			for y in range(-90, 91, 6):
				want = wanted(m, (x + .5, y + .5))
				if want is None:
					continue
				points += 1
				got = tuple(pixels[((200 + y) * WIDTH + 200 + x) * 3:][:3])
				if max(abs(p - q) for p, q in zip(got, want)) >= 40:
					wrong += 1
		if wrong or points < 200:
			bad += 1
			print('NG', mode, parent, middle, animated, 'wrong %d of %d points' % (wrong, points))
sys.exit(1 if bad else 0)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
