#!/bin/sh
# Verifies that SVG image font-weight relative keywords (bolder, lighter) follow
# CSS Fonts Level 4 section 2.2: inherited 300 + bolder -> 400 (regular, not
# bold), and inherited 900 + lighter -> 700 (bold, not regular).
# Last line: browser-svg-font-weight-relative-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-font-weight-relative-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-font-weight-relative-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-font-weight-relative.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}</style>
<img src='data:image/svg+xml;utf8,<svg xmlns="http://www.w3.org/2000/svg" width="320" height="120" font-size="36" fill="black"><text x="10" y="45" font-weight="400">MMMM</text><text x="160" y="45" font-weight="300"><tspan font-weight="bolder">MMMM</tspan></text><text x="10" y="100" font-weight="700">MMMM</text><text x="160" y="100" font-weight="900"><tspan font-weight="lighter">MMMM</tspan></text></svg>'>
HTML

timeout 60 "$browser" --render --output="$work/out.ppm" --width=320 --height=120 --settle-ms=300 "$work/test.html" > "$work/out.log" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 - "$work/out.ppm" <<'PY'
import sys

with open(sys.argv[1], 'rb') as f:
	f.readline()
	l = f.readline()
	while l.startswith(b'#'): l = f.readline()
	w, h = map(int, l.split())
	f.readline()
	pix = f.read()

def ink(x0, y0, x1, y1):
	n = 0
	for y in range(y0, y1):
		for x in range(x0, x1):
			r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
			if r < 128 and g < 128 and b < 128:
				n += 1
	return n

ref400 = ink(0, 0, 155, 58)
got_bolder = ink(155, 0, 320, 58)
ref700 = ink(0, 60, 155, 118)
got_lighter = ink(155, 60, 320, 118)

ok = (ref400 > 100 and ref700 > ref400 and
      abs(got_bolder - ref400) <= max(20, int(ref400 * 0.05)) and
      abs(got_lighter - ref700) <= max(20, int(ref700 * 0.05)))
print(('PASS' if ok else 'FAIL'), f'ref400={ref400} bolder300={got_bolder} ref700={ref700} lighter900={got_lighter}')
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
