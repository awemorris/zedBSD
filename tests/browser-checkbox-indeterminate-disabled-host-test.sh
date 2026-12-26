#!/bin/sh
# Checks via --render pixel inspection that checkboxes render indeterminate
# state (horizontal bar, overriding checked) and that checkboxes and radios
# render disabled state in muted gray (HTML Standard sections 4.10.5.1.15,
# 4.10.5.1.16, 4.10.18.5), including after a single post-render dynamic
# property change per page.
# Last line: browser-checkbox-indeterminate-disabled-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-checkbox-indeterminate-disabled-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-checkbox-indeterminate-disabled}
name=browser-checkbox-indeterminate-disabled-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

cat > "$work/row.html" <<'HTML'
<!DOCTYPE html><style>
body { margin: 0; background: #fff; font-size: 0; }
input { width: 24px; height: 24px; margin: 8px; vertical-align: top; }
</style>
<input type=checkbox id=c0><input type=checkbox checked id=c1><input type=checkbox id=c2><input type=checkbox checked id=c3><input type=checkbox id=c4 disabled><input type=checkbox disabled id=c5><input type=checkbox checked disabled id=c6><input type=radio id=r0><input type=radio checked disabled id=r1><input type=radio disabled id=r2>
<script>c2.indeterminate = c3.indeterminate = c4.indeterminate = true;</script>
HTML

timeout 60 "$browser" --render --output="$work/row.ppm" --width=420 --height=44 --settle-ms=400 "$work/row.html" > "$work/row.out" 2>&1 || {
	echo "FAIL row (render)"
	failed=1
}

if [ "$failed" -eq 0 ]; then
	/usr/bin/python3 - "$work/row.ppm" <<'PY' || failed=1
import sys

with open(sys.argv[1], 'rb') as f:
	f.readline()
	line = f.readline()
	while line.startswith(b'#'):
		line = f.readline()
	w, h = map(int, line.split())
	f.readline()
	pix = f.read()

def analyze(idx):
	# Each control is 24px + 16px margin = 40px pitch; box is at [idx*40+8 .. idx*40+32), y=[8..32)
	x0 = idx * 40 + 8
	y0 = 8
	blue = 0
	gray_fill = 0
	dark_frame = 0
	light_frame = 0
	white_xs = []
	white_ys = []
	for y in range(y0, y0 + 24):
		for x in range(x0, x0 + 24):
			r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
			if b > 200 and r < 50:
				blue += 1
			elif abs(r - g) < 10 and abs(g - b) < 10:
				if 170 <= r <= 220:
					gray_fill += 1
				if 100 <= r <= 140:
					dark_frame += 1
				if 185 <= r <= 225 and (x == x0 or x == x0 + 23 or y == y0 or y == y0 + 23):
					light_frame += 1
				if r > 245 and x0 + 2 <= x < x0 + 22 and y0 + 2 <= y < y0 + 22:
					white_xs.append(x)
					white_ys.append(y)
	wx = (max(white_xs) - min(white_xs) + 1) if white_xs else 0
	wy = (max(white_ys) - min(white_ys) + 1) if white_ys else 0
	return dict(blue=blue, gray_fill=gray_fill, dark_frame=dark_frame, light_frame=light_frame, wx=wx, wy=wy)

ok = True
def check(label, cond, info):
	global ok
	if cond:
		print('PASS', label)
	else:
		print('FAIL', label, info)
		ok = False

a0 = analyze(0) # unchecked
check('unchecked-frame', a0['blue'] == 0 and a0['dark_frame'] >= 60, a0)

a1 = analyze(1) # checked
check('checked-square-mark', a1['blue'] >= 300 and a1['wx'] >= 6 and abs(a1['wx'] - a1['wy']) <= 2, a1)

a2 = analyze(2) # indeterminate
check('indeterminate-bar', a2['blue'] >= 300 and a2['wx'] >= 10 and a2['wy'] >= 2 and a2['wx'] >= a2['wy'] * 2, a2)

a3 = analyze(3) # checked + indeterminate (indeterminate wins)
check('checked-indet-bar', a3['blue'] >= 300 and a3['wx'] >= 10 and a3['wy'] >= 2 and a3['wx'] >= a3['wy'] * 2, a3)

a4 = analyze(4) # disabled + indeterminate
check('disabled-indet', a4['blue'] == 0 and a4['gray_fill'] >= 300 and a4['wx'] >= 10 and a4['wy'] >= 2 and a4['wx'] >= a4['wy'] * 2, a4)

a5 = analyze(5) # disabled unchecked
check('disabled-unchecked', a5['blue'] == 0 and a5['dark_frame'] == 0 and a5['light_frame'] >= 60, a5)

a6 = analyze(6) # disabled checked
check('disabled-checked', a6['blue'] == 0 and a6['gray_fill'] >= 300 and a6['wx'] >= 6 and abs(a6['wx'] - a6['wy']) <= 2, a6)

a8 = analyze(8) # disabled checked radio
check('disabled-checked-radio', a8['blue'] == 0 and a8['gray_fill'] >= 300 and a8['wx'] >= 6, a8)

a9 = analyze(9) # disabled unchecked radio
check('disabled-unchecked-radio', a9['blue'] == 0 and a9['dark_frame'] == 0 and a9['light_frame'] >= 60, a9)

sys.exit(0 if ok else 1)
PY
fi

# Post-render single dynamic-change tests (one change per page after initial layout)
check_dyn() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><style>
body { margin: 0; background: #fff; }
input { width: 24px; height: 24px; margin: 8px; }
</style>
<input type=checkbox id=e $2>
<script>setTimeout(function () { $3 }, 500);</script>
HTML
	timeout 60 "$browser" --render --output="$work/$1.ppm" --width=60 --height=44 --settle-ms=1200 "$work/$1.html" > "$work/$1.out" 2>&1 || {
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

blue = 0
gray_fill = 0
white_xs = []
white_ys = []
for y in range(8, 32):
	for x in range(8, 32):
		r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
		if b > 200 and r < 50:
			blue += 1
		elif abs(r - g) < 10 and abs(g - b) < 10:
			if 170 <= r <= 220:
				gray_fill += 1
			if r > 245 and 10 <= x < 30 and 10 <= y < 30:
				white_xs.append(x)
				white_ys.append(y)
wx = (max(white_xs) - min(white_xs) + 1) if white_xs else 0
wy = (max(white_ys) - min(white_ys) + 1) if white_ys else 0
mode = sys.argv[3]
if mode == 'indet':
	ok = blue >= 300 and wx >= 10 and wy >= 2 and wx >= wy * 2
elif mode == 'dis':
	ok = blue == 0 and gray_fill >= 300
else:
	ok = False
print(('PASS ' if ok else 'FAIL ') + sys.argv[2], dict(blue=blue, gray_fill=gray_fill, wx=wx, wy=wy))
sys.exit(0 if ok else 1)
PY
}

check_dyn dyn-indet "" "e.indeterminate = true;" indet
check_dyn dyn-dis "checked" "e.disabled = true;" dis

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
