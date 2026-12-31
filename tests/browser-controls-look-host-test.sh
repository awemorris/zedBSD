#!/bin/sh
# Checks how form controls look: a tick in a checkbox, round radio buttons, thin round frames of
# buttons and fields the page does not style, the borders of those it styles, the pale look of
# disabled ones, and the swatch of a color input.  Each probe's color was read in Chromium.
# Last line: browser-controls-look-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-controls-look-host-test.sh [WORK_DIR]
#   PICTURE=file.png checks a picture of the page made by another browser instead.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-controls-look-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-controls-look}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

# Each control is 40 by 40 pixels, in a cell of 50 pixels of a row of ten.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>controls</title>
<style>body { margin: 0; background: #fff; } div { position: absolute; width: 50px; height: 50px; }
div > * { position: absolute; left: 0; top: 0; margin: 0; width: 40px; height: 40px; box-sizing: border-box; }</style>
<script>
[
	'<input type=checkbox>', '<input type=checkbox checked>', '<input type=checkbox checked disabled>', '<input type=radio>', '<input type=radio checked>',
	'<input type=radio checked disabled>', '<button></button>', '<button disabled></button>', '<input type=submit value="">', '<input type=submit value="" disabled>',
	'<input>', '<input disabled>', '<textarea></textarea>', '<textarea disabled></textarea>', '<select></select>',
	'<input type=color value=#ff8800>', '<button style="background: #def"></button>', '<input style="background: #def">', '<button style="border: 1px solid red"></button>',
	'<button style="appearance: none"></button>'
].forEach((markup, index) => {
	document.write('<div style="left:' + index % 10 * 50 + 'px;top:' + Math.floor(index / 10) * 50 + 'px">' + markup + '</div>');
});
</script>
HTML
picture=${PICTURE:-}
if [ -z "$picture" ]; then
	picture=$work/page.ppm
	timeout 60 "$browser" --render --settle-ms=300 --output="$picture" --width=500 --height=100 "$work/page.html" > "$work/out" 2>&1 || { echo "$name: FAIL (render)"; exit 1; }
fi
if /usr/bin/python3 -I - "$picture" <<'PY'
import sys
from PIL import Image

WHITE, BLUE, FRAME, FACE = (255, 255, 255), (0, 117, 255), (118, 118, 118), (239, 239, 239)
PALE, PALE_FACE = (209, 209, 209), (250, 250, 250)
# A control's number, what is looked at, its place in the control, and the color there.
PROBES = [
    (0, 'a checkbox has a frame', 20, 0, FRAME), (0, 'and is white inside', 20, 20, WHITE),
    (1, 'a checked one is blue', 5, 5, BLUE), (1, 'its tick goes down', 15, 26, WHITE), (1, 'and up to the right', 29, 12, WHITE),
    (1, 'with nothing over its start', 14, 14, BLUE), (1, 'and nothing at the right', 32, 28, BLUE),
    (2, 'a disabled one is gray', 5, 5, (203, 203, 203)),
    (3, 'a radio button is round', 3, 3, WHITE), (3, 'with a frame', 20, 0, FRAME),
    (4, 'a checked one has a blue frame', 20, 0, 'blue'), (4, 'a blue dot', 20, 20, BLUE), (4, 'and white between', 20, 4, WHITE), (4, 'and is round', 3, 3, WHITE),
    (5, 'a disabled one has a gray dot', 20, 20, (203, 203, 203)),
    (6, 'a button has a thin frame', 20, 0, FRAME), (6, 'its face inside', 20, 1, FACE), (6, 'on the right too', 39, 20, FRAME), (6, 'and one pixel only', 38, 20, FACE),
    (6, 'its corner is round', 0, 0, 'round'),
    (7, 'a disabled button keeps its face', 20, 20, FACE), (7, 'its frame too', 20, 0, PALE),
    (8, 'a submit button has a thin frame', 20, 39, FRAME), (8, 'and its face', 20, 38, FACE), (9, 'a disabled one too', 20, 20, FACE),
    (10, 'a field has a thin frame', 0, 20, FRAME), (10, 'white inside', 1, 20, WHITE), (10, 'its corner is round', 0, 0, 'round'),
    (11, 'a disabled field is pale', 20, 20, PALE_FACE), (11, 'its frame too', 0, 20, PALE),
    (12, 'a textarea has a thin frame', 20, 0, FRAME), (13, 'a disabled one is pale', 20, 20, PALE_FACE),
    (14, 'a select has a thin frame', 20, 0, FRAME), (14, 'white inside', 5, 20, WHITE),
    (15, 'a color input shows its color', 20, 20, (255, 136, 0)), (15, 'in a gray frame', 20, 6, (119, 119, 119)), (15, 'on a button', 20, 3, FACE),
    (16, 'a styled button keeps its borders', 1, 20, 'light'), (16, 'the right one darker', 38, 20, 'dark'),
    (17, 'a styled field too', 1, 20, 'dark'), (17, 'the right one lighter', 38, 20, 'light'),
    (18, 'a border of the page is drawn', 20, 0, (255, 0, 0)), (19, 'a button without appearance has its borders', 38, 20, 'dark')
]
image = Image.open(sys.argv[1]).convert('RGB')
failed = 0
for number, what, x, y, want in PROBES:
    got = image.getpixel((number % 10 * 50 + x, number // 10 * 50 + y))
    if want == 'blue':
        good = got[0] <= 40 and got[2] == 255
    elif want == 'light':
        good = 160 <= got[0] <= 225 and got[0] == got[1] == got[2]
    elif want == 'round':
        # A corner pixel the curve crosses: the frame covers about a third of it (a square corner would be the frame's gray).
        good = got[0] >= 190 and got[0] == got[1] == got[2]
    elif want == 'dark':
        good = got[0] <= 110 and got[0] == got[1] == got[2]
    else:
        good = max(abs(a - b) for a, b in zip(got, want)) <= 8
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
