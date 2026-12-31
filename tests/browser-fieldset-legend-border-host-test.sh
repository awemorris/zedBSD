#!/bin/sh
# Checks how a fieldset is painted around its legend: the top border runs
# through the middle of a taller legend, the borders leave the legend's box
# free, and the background starts at the top border (HTML 15.3.13).
# Last line: browser-fieldset-legend-border-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-fieldset-legend-border-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-fieldset-legend-border}
name=browser-fieldset-legend-border-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The legends are 40 wide from 20 of the border box, 24 tall over a border of 4 and 10 tall over one of 20.
cat > "$work/test.html" <<'HTML'
<!doctype html>
<style>
body { margin: 0; background: #fff; }
fieldset { box-sizing: border-box; margin: 0; padding: 0 16px; width: 200px; height: 80px; position: absolute; left: 0;
	min-width: 0; border: 4px solid #f00; background: #ff0; }
legend { padding: 0; width: 40px; height: 24px; }
</style>
<fieldset style="top:0"><legend></legend></fieldset>
<fieldset style="top:100px;border-radius:12px"><legend></legend></fieldset>
<fieldset style="top:200px;border-width:20px;padding:0"><legend style="height:10px"></legend></fieldset>
<fieldset style="top:300px"><div></div></fieldset>
HTML

timeout 60 "$browser" --render --output="$work/picture.ppm" --width=220 --height=400 "$work/test.html" > /dev/null 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/picture.ppm" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
fields = data.split(None, 4)
width = int(fields[1])
pixels = data[-width * int(fields[2]) * 3:]
names = {(255, 0, 0): 'border', (255, 255, 0): 'ground', (255, 255, 255): 'page'}
failed = 0

def check(label, x, y, want):
	global failed
	at = (y * width + x) * 3
	got = names.get(tuple(pixels[at:at + 3]), tuple(pixels[at:at + 3]))
	print(('PASS ' if got == want else 'FAIL ') + label + ('' if got == want else f': {got}, not {want}'))
	if got != want:
		failed = 1

for top, kind in ((0, 'square'), (100, 'round')):
	check(kind + '-above', 100, top + 9, 'page')
	check(kind + '-top', 100, top + 11, 'border')
	check(kind + '-top-end', 100, top + 14, 'ground')
	check(kind + '-before-legend', 18, top + 11, 'border')
	check(kind + '-legend-over', 40, top + 5, 'page')
	check(kind + '-legend-at-border', 40, top + 11, 'ground')
	check(kind + '-after-legend', 61, top + 11, 'border')
	check(kind + '-bottom', 40, top + 77, 'border')
	check(kind + '-left', 1, top + 40, 'border')
check('tall-border-top', 100, 201, 'border')
check('tall-border-legend', 40, 210, 'ground')
check('no-legend-top', 40, 301, 'border')
sys.exit(failed)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
