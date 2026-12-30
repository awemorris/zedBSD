#!/bin/sh
# Checks the scroll bar of a list box (a select of several rows): its track, its arrows and its thumb
# in the room the box keeps for it, by the box's size, direction, scheme and scrollbar-width, and
# that the rows beside it start or end at it.  Each probe's color was read in Chromium.
# Last line: browser-list-box-bar-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-box-bar-host-test.sh [WORK_DIR]
#   PICTURE=file.png checks a picture of the page (700 by 220) made by another browser instead.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-list-box-bar-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-box-bar}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>list boxes</title>
<style>body { margin: 0; background: #fff; } select { position: absolute; top: 0; box-sizing: border-box; width: 60px; height: 200px; margin: 0; padding: 0; border: 0; }</style>
<script>
[
	['', 20], ['', 40], ['', 3], ['height:60px', 20], ['height:40px', 20], ['height:30px', 20],
	['color-scheme:dark', 20], ['scrollbar-width:thin', 20], ['scrollbar-width:none', 20], ['', 20]
].forEach(([style, rows], index) => {
	document.write('<select size=3 ' + (index === 9 ? 'dir=rtl ' : '') + 'style="left:' + index * 70 + 'px;' + style + '">' +
	    '<option style="height:17px;min-height:0;padding:0">x</option>'.repeat(rows) + '</select>');
});
document.querySelectorAll('select')[1].scrollTop = 100000;
document.querySelectorAll('select')[0].scrollTop = 50;
</script>
HTML
picture=${PICTURE:-}
if [ -z "$picture" ]; then
	[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
	picture=$work/page.ppm
	timeout 60 "$browser" --render --settle-ms=300 --output="$picture" --width=700 --height=220 "$work/page.html" > "$work/out" 2>&1 || { echo "$name: FAIL (render)"; exit 1; }
fi
if /usr/bin/python3 -I - "$picture" <<'PY'
import sys
from PIL import Image

TRACK, THUMB, WHITE = (252, 252, 252), (139, 139, 139), (255, 255, 255)
# A box's number, what is looked at, its place in the box, and the color there.
PROBES = [
    (0, 'the track has its color', 47, 25, TRACK), (0, 'the up arrow has a base', 52, 9, THUMB), (0, 'and a narrow top', 48, 7, TRACK), (0, 'the down arrow has a base', 52, 190, THUMB),
    (0, 'nothing is over the thumb of the scrolled box', 52, 39, TRACK), (0, 'its thumb starts by the place', 52, 45, THUMB), (0, 'it is as wide as nine pixels', 48, 90, THUMB),
    (0, 'with the track at its left', 46, 90, TRACK), (0, 'and at its right', 58, 90, TRACK), (0, 'it ends by the share shown', 52, 134, THUMB), (0, 'with the track under it', 52, 141, TRACK),
    (1, 'the thumb of a box at its end is down', 52, 178, THUMB), (1, 'it is shorter', 52, 131, TRACK), (1, 'it stops before the arrow', 52, 184, TRACK),
    (2, 'a box that fits has a track', 52, 100, TRACK), (2, 'and arrows', 52, 9, THUMB), (2, 'but no thumb', 52, 20, TRACK),
    (3, 'a thumb is not too short', 52, 31, THUMB), (3, 'nor too long', 52, 37, TRACK), (4, 'a short box has a short one', 52, 20, THUMB), (4, 'and no more', 52, 25, TRACK),
    (5, 'a shorter one has arrows alone', 52, 14, TRACK), (5, 'the up one', 52, 8, THUMB), (5, 'the down one', 52, 21, THUMB),
    (6, 'the dark scheme has its track', 47, 25, (44, 44, 44)), (6, 'and its thumb', 52, 50, (159, 159, 159)),
    (7, 'a thin one is ten pixels wide', 49, 25, WHITE), (7, 'with its track', 51, 25, TRACK), (7, 'a thumb', 52, 50, THUMB), (7, 'as wide as six pixels', 58, 50, TRACK), (7, 'and a small arrow', 55, 5, THUMB),
    (8, 'a box without a bar has none', 52, 9, WHITE), (8, 'nor a thumb', 52, 50, WHITE),
    (9, 'a right to left box has it at the left', 7, 50, THUMB), (9, 'with its track', 2, 25, TRACK), (9, 'and none at the right', 52, 25, WHITE)
]
image = Image.open(sys.argv[1]).convert('RGB')
failed = 0
for number, what, x, y, want in PROBES:
    got = image.getpixel((number * 70 + x, y))
    good = max(abs(a - b) for a, b in zip(got, want)) <= 2
    print('%s %d %s: %s' % ('ok' if good else 'FAIL', number, what, got))
    failed |= not good
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
