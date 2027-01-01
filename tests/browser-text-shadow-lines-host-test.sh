#!/bin/sh
# Checks that a text's shadow is of its underline, overline and line-through too: a sharp one, a blurred one, one under
# a text of spaces alone, one of a part of an underlined text, and one of a vertical line (CSS Text Decoration 3
# section 4).
# Last line: browser-text-shadow-lines-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-shadow-lines-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-shadow-lines}
name=browser-text-shadow-lines-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Transparent texts on rows of 100 px: each has green lines 4 px thick, and red shadows 30 px under (or beside) them.
cat > "$work/test.html" <<'HTML'
<!doctype html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
div { position: absolute; left: 20px; font: 40px/50px monospace; white-space: pre; color: transparent;
    text-decoration: underline #0f0 4px; text-decoration-skip-ink: none; text-shadow: 0 30px #f00; }
</style>
<div style="top:0">aaaa</div>
<div style="top:100px;text-decoration-line:overline">aaaa</div>
<div style="top:200px;text-decoration-line:line-through">----</div>
<div style="top:300px">    </div>
<div style="top:400px;text-shadow:0 30px 4px #f00">aaaa</div>
<div style="top:500px;text-shadow:none">aa<span style="text-shadow:0 30px #f00">aa</span></div>
<div style="top:600px;text-decoration-line:none">aaaa</div>
<div style="top:700px;writing-mode:vertical-rl;text-shadow:-30px 0 #f00;left:60px">aa</div>
HTML

timeout 60 "$browser" --render --output="$work/picture.ppm" --width=200 --height=800 "$work/test.html" > /dev/null 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/picture.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = (int(field) for field in data.split(None, 4)[1:3])
pixels = data[-width * height * 3:]
failed = 0

def at(x, y):
	return tuple(pixels[(y * width + x) * 3:(y * width + x) * 3 + 3])

def check(label, got, want):
	global failed
	print(('PASS ' if got == want else 'FAIL ') + label + ('' if got == want else f': {got}, not {want}'))
	if got != want:
		failed = 1

def lines(top, color, turned=False):
	"""The rows (or the columns) of a block of 100 rows with a run of 40 pixels of a color: the place, and the run's ends."""
	found = []
	for place in range(width if turned else 100):
		if turned:
			run = [y for y in range(100) if at(place, top + y) == color]
		else:
			run = [x for x in range(width) if at(x, top + place) == color]
		if len(run) >= 40 and run[-1] - run[0] + 1 == len(run):
			found.append((place, run[0], run[-1]))
	return found

green, red = (0, 255, 0), (255, 0, 0)
for label, top in (('underline', 0), ('overline', 100), ('line-through', 200), ('spaces', 300)):
	line = lines(top, green)
	check(label, (len(line), lines(top, red)), (4, [(place + 30, first, last) for place, first, last in line]))

# The blurred shadow: red in the middle of the line, faded, and as wide as it.
line = lines(400, green)
across = [at(x, 400 + line[1][0] + 30)[1] for x in range(line[0][1] + 8, line[0][2] - 8)]
check('blurred', max(across) < 160, True)

# The shadow of the second half alone, and none without a line.
line = lines(500, green)
middle = (line[0][1] + line[0][2] + 1) // 2
check('part', lines(500, red), [(place + 30, middle, last) for place, first, last in line])
check('no-line', lines(600, red), [])

line = lines(700, green, True)
check('vertical', (len(line), lines(700, red, True)), (4, [(place - 30, first, last) for place, first, last in line]))
sys.exit(failed)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
