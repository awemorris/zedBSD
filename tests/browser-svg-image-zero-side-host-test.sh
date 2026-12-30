#!/bin/sh
# Checks how an SVG picture with a zero width or height attribute, or with
# only one of them, is drawn: an <img> of the first stretches neither axis,
# a background of it draws nothing, and a background of the second is tiled
# at its own side and the area's other.
# Last line: browser-svg-image-zero-side-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-image-zero-side-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-image-zero-side}
name=browser-svg-image-zero-side-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>body { margin: 0; } img, div { position: absolute; width: 100px; height: 40px; }</style>
<body><script>
['width="0" height="20"', 'width="20" height="0"', 'width="0" height="20" viewBox="0 0 20 10"', 'width="20" height="20"',
 'width="20"', 'height="20"', 'width="20"|auto 20px', 'width="20"|60px auto'].forEach(function (row, index) {
	var parts = row.split('|');
	var url = 'data:image/svg+xml,' + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" ' + parts[0] +
		'><rect width="10" height="10" fill="red"/></svg>');
	var image = new Image();
	image.src = url;
	image.style.top = index * 50 + 'px';
	var box = document.createElement('div');
	box.style.cssText = 'left:200px;top:' + index * 50 + 'px;background-image:url("' + url + '")';
	if (parts[1])
		box.style.backgroundSize = parts[1];
	document.body.append(image, box);
});
</script>
HTML

timeout 60 "$browser" --render --settle-ms=500 --width=400 --height=400 --output="$work/out.ppm" "$work/test.html" < /dev/null > "$work/run.txt" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}
/usr/bin/python3 -I - "$work/out.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys
with open(sys.argv[1], 'rb') as file:
    file.readline()
    width, height = map(int, file.readline().split())
    file.readline()
    data = file.read()


def red(x, y):
    at = (y * width + x) * 3
    return data[at:at + 3] == b'\xff\x00\x00'


def runs(row, left):
    """The red columns and rows of a box, as starts and ends along its middle red line and column."""
    points = [(x, y) for y in range(40) for x in range(100) if red(left + x, row * 50 + y)]
    if not points:
        return 'none'
    first = ''.join('#' if red(left + x, row * 50) else '.' for x in range(100))
    side = ''.join('#' if red(left, row * 50 + y) else '.' for y in range(40))
    return f'{first.count(".#") + (first[0] == "#")}x{len(first) - len(first.lstrip("#"))} {side.count(".#") + (side[0] == "#")}x{len(side) - len(side.lstrip("#"))}'


want = [('1x10 1x10', 'none'), ('1x10 1x10', 'none'), (None, 'none'), ('1x50 1x20', '5x10 2x10'),
        ('1x50 1x10', '5x10 1x10'), ('1x10 1x20', '1x10 2x10'), (None, '5x10 2x10'), (None, '2x30 1x10')]
bad = 0
for row, (image, box) in enumerate(want):
    for left, expected in ((0, image), (200, box)):
        got = runs(row, left)
        if expected is not None and got != expected:
            print(f'row {row} at {left}: {got}, not {expected}')
            bad = 1
sys.exit(bad)
PY
echo "$name: PASS"
