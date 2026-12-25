#!/bin/sh
# Checks via --render pixel inspection that outside ul/ol list markers use the
# list item's color (and ::marker color when specified) rather than the color
# of an inner block child, while inside markers remain unchanged (CSS Lists 3
# section 3.1, CSS Pseudo-Elements 4 section 4.1).
# Last line: browser-list-marker-color-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-color-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-color}
name=browser-list-marker-color-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<style>
body { margin: 0; font: 20px/30px monospace; padding-left: 50px; }
ul, ol { margin: 0; padding: 0; }
li { color: red; }
p { color: lime; margin: 0; }
li.m::marker { color: blue; }
</style>
<ul><li><p>a</p></ul>
<ul style="list-style-position:inside"><li><p>a</p></ul>
<ul><li><div><p>a</p></div></ul>
<ol><li><p>a</p></ol>
<ul><li class=m><p>a</p></ul>
HTML

timeout 60 "$browser" --render --output="$work/out.ppm" --width=200 --height=200 --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/out.ppm" <<'PY'
import sys

with open(sys.argv[1], 'rb') as f:
	f.readline()
	line = f.readline()
	while line.startswith(b'#'):
		line = f.readline()
	w, h = map(int, line.split())
	f.readline()
	pix = f.read()

rows = [pix[y * w * 3:(y + 1) * w * 3] for y in range(h)]

def count_rgb(y0, y1, x0, x1):
	red = green = blue = 0
	for y in range(y0, y1):
		row = rows[y]
		for x in range(x0, x1):
			r, g, b = row[x * 3], row[x * 3 + 1], row[x * 3 + 2]
			if r > 200 and g < 80 and b < 80:
				red += 1
			elif g > 200 and r < 80 and b < 80:
				green += 1
			elif b > 200 and r < 80 and g < 80:
				blue += 1
	return red, green, blue

failed = 0
def check(label, ok, detail):
	global failed
	if ok:
		print('PASS ' + label)
	else:
		print('FAIL ' + label + ': ' + detail)
		failed = 1

r, g, b = count_rgb(0, 30, 0, 50)
tr, tg, tb = count_rgb(0, 30, 50, 100)
check('outside-ul-p', r > 0 and g == 0 and tg > 0 and tr == 0, f'marker=({r},{g},{b}) text=({tr},{tg},{tb})')

r, g, b = count_rgb(30, 60, 50, 100)
tr, tg, tb = count_rgb(60, 90, 50, 100)
check('inside-ul-p', r > 0 and g == 0 and tg > 0 and tr == 0, f'marker=({r},{g},{b}) text=({tr},{tg},{tb})')

r, g, b = count_rgb(90, 120, 0, 50)
tr, tg, tb = count_rgb(90, 120, 50, 100)
check('outside-ul-div-p', r > 0 and g == 0 and tg > 0 and tr == 0, f'marker=({r},{g},{b}) text=({tr},{tg},{tb})')

r, g, b = count_rgb(120, 150, 0, 50)
tr, tg, tb = count_rgb(120, 150, 50, 100)
check('outside-ol-p', r > 0 and g == 0 and tg > 0 and tr == 0, f'marker=({r},{g},{b}) text=({tr},{tg},{tb})')

r, g, b = count_rgb(150, 180, 0, 50)
tr, tg, tb = count_rgb(150, 180, 50, 100)
check('marker-pseudo-override', b > 0 and r == 0 and g == 0 and tg > 0, f'marker=({r},{g},{b}) text=({tr},{tg},{tb})')

print('DONE ' + ('PASS' if failed == 0 else 'FAIL'))
sys.exit(failed)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
