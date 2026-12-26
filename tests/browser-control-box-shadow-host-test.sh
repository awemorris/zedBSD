#!/bin/sh
# Checks via --render pixel inspection that form controls (input, button,
# select, textarea, checkbox, range, submit) paint both outer and inset
# box-shadow (CSS Backgrounds and Borders 3 section 7.1), including after
# a single post-render dynamic style change per page.
# Last line: browser-control-box-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-box-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-box-shadow}
name=browser-control-box-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

cat > "$work/controls.html" <<'HTML'
<!DOCTYPE html><style>
body { margin: 10px; background: #fff; font-size: 0; }
.r > * { box-shadow: 0 0 0 6px #f00; margin: 10px; width: 60px; height: 30px; box-sizing: border-box; vertical-align: top; }
.i > * { box-shadow: inset 0 0 0 6px #00f; margin: 10px; width: 60px; height: 30px; box-sizing: border-box; vertical-align: top; }
</style>
<div class=r><input><button>b</button><select><option>s</select><textarea></textarea><input type=checkbox><input type=range><input type=submit></div>
<div class=i><input><button>b</button><select><option>s</select><textarea></textarea><input type=checkbox><input type=range><input type=submit></div>
HTML

timeout 60 "$browser" --render --output="$work/controls.ppm" --width=640 --height=140 --settle-ms=400 "$work/controls.html" > "$work/controls.out" 2>&1 || {
	echo "FAIL controls (render)"
	failed=1
}

if [ "$failed" -eq 0 ]; then
	/usr/bin/python3 - "$work/controls.ppm" <<'PY' || failed=1
import sys

with open(sys.argv[1], 'rb') as f:
	f.readline()
	line = f.readline()
	while line.startswith(b'#'):
		line = f.readline()
	w, h = map(int, line.split())
	f.readline()
	pix = f.read()

def count_color(x0, y0, x1, y1, want):
	n = 0
	for y in range(max(0, y0), min(h, y1)):
		for x in range(max(0, x0), min(w, x1)):
			r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
			if want == 'red' and r > 200 and g < 50 and b < 50:
				n += 1
			elif want == 'blue' and b > 200 and r < 50 and g < 50:
				n += 1
	return n

names = ['input', 'button', 'select', 'textarea', 'checkbox', 'range', 'submit']
ok = True
for idx, label in enumerate(names):
	# Each control is 60px wide + 20px horizontal margin = 80px pitch, starting at x=10
	cx = 10 + idx * 80
	# Row 1: y=10..60 (margin 10 + box 30 + margin 10), outer red shadow around box
	r_outer = count_color(cx, 10, cx + 80, 62, 'red')
	# Row 2: y=60..115, inset blue shadow inside box
	r_inset = count_color(cx, 60, cx + 80, 115, 'blue')
	if r_outer < 400:
		print('FAIL outer', label, r_outer)
		ok = False
	else:
		print('PASS outer', label, r_outer)
	if r_inset < 300:
		print('FAIL inset', label, r_inset)
		ok = False
	else:
		print('PASS inset', label, r_inset)
sys.exit(0 if ok else 1)
PY
fi

# Post-render single dynamic-change tests (one change per page after initial layout)
check_dyn() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><style>
body { margin: 20px; background: #fff; }
input { width: 80px; height: 30px; box-sizing: border-box; box-shadow: $2; }
</style>
<input id=e>
<script>setTimeout(function () { $3 }, 500);</script>
HTML
	timeout 60 "$browser" --render --output="$work/$1.ppm" --width=160 --height=90 --settle-ms=1200 "$work/$1.html" > "$work/$1.out" 2>&1 || {
		echo "FAIL $1 (render)"
		failed=1
		return
	}
	/usr/bin/python3 - "$work/$1.ppm" "$1" "$4" <<'PY' || failed=1
import sys

with open(sys.argv[1], 'rb') as f:
	f.readline()
	line = f.readline()
	while line.startswith(b'#'):
		line = f.readline()
	w, h = map(int, line.split())
	f.readline()
	pix = f.read()

want = sys.argv[3]
n = 0
for y in range(h):
	for x in range(w):
		r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
		if want == 'green' and g > 200 and r < 50 and b < 50:
			n += 1
		elif want == 'magenta' and r > 200 and b > 200 and g < 50:
			n += 1
if n < 300:
	print('FAIL', sys.argv[2], want, n)
	sys.exit(1)
print('PASS', sys.argv[2], want, n)
PY
}

check_dyn dyn-outer "0 0 0 6px #f00" "e.style.boxShadow = '0 0 0 6px #0f0'" green
check_dyn dyn-inset "inset 0 0 0 6px #00f" "e.style.boxShadow = 'inset 0 0 0 6px #f0f'" magenta

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
