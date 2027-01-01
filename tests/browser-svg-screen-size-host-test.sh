#!/bin/sh
# Checks that an svg picture of a screen's size, and a wide sprite of small
# pictures, are drawn at their own pixels: thin bars keep their sharp sides.
# Last line: browser-svg-screen-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-screen-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-svg-screen-size-host-test
work=${1:-$root/build/tmp/browser-svg-screen-size}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A screen of bars five pixels wide, and a sprite whose part far to the right is shown in a small box.
/usr/bin/python3 -I - "$work" <<'PY'
import sys
for name, width, height in (('screen', 1920, 1200), ('sprite', 9996, 286)):
    bars = ''.join(f'<rect x="{x}" y="0" width="5" height="{height}" fill="#102040"/>' for x in range(0, width, 12))
    open(f'{sys.argv[1]}/{name}.svg', 'w').write(f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}">{bars}</svg>')
PY
cat > "$work/screen.html" <<'HTML'
<!doctype html><body style="margin:0"><div style="width:1920px;height:1200px;background:url(screen.svg)"></div>
HTML
cat > "$work/sprite.html" <<'HTML'
<!doctype html><body style="margin:0"><div style="width:240px;height:100px;background:url(sprite.svg) -4800px 0"></div>
HTML
failed=0
for page in screen sprite; do
	timeout 60 "$browser" --render --settle-ms=100 --width=240 --height=100 --output="$work/$page.ppm" "$work/$page.html" > "$work/$page.log" 2>&1

	# Only the color of the bars and that of the ground are there, each at its columns.
	got=$(/usr/bin/python3 -I - "$work/$page.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read().split(b'\n', 3)[3]
row = [data[(50 * 240 + x) * 3:][:3].hex() for x in range(240)]
print(sum(color != ('102040' if x % 12 < 5 else 'ffffff') for x, color in enumerate(row)))
PY
)
	if [ "$got" != 0 ]; then
		echo "$page: ${got:-no} pixels of 240 are not those of the picture"
		failed=1
	fi
done
if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
