#!/bin/sh
# Checks that what is chosen on Settings' Display page can be read: the words
# and the pictures on every block filled with the accent (the desktop's display
# in the arrangement, and the resolution, the scale and the angle in use), in
# the light and the dark appearance.
#
#   sh tests/settings-display-selected-host-test.sh [WORKDIR]
#
# Settings' host renderer (tests/settings-host-build.sh) draws the page with
# the two displays of tests/settings-display-selected-host-stubs.c, and the
# picture is measured.  The last line is "settings-display-selected: PASS" or
# "settings-display-selected: FAIL".
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/settings-display-selected}
mkdir -p "$WORK/home" || exit 2
WORK=$(cd "$WORK" && pwd)
cd "$ROOT" || exit 2

# The renderer, with the two displays.
if ! sh tests/settings-host-build.sh "$WORK/build" tests/settings-display-selected-host-stubs.c > "$WORK/build.log" 2>&1; then
	tail -n 20 "$WORK/build.log"
	echo "settings-display-selected: FAIL (did not build)"
	exit 1
fi

# The page in the two appearances, tall enough to hold every card.
status=0
for look in light dark; do
	flag=
	[ "$look" = dark ] && flag=--dark
	if ! HOME="$WORK/home" HOST_ADMIN=1 timeout 60 "$WORK/build/settings-render" --page=display --size=1000x1900 $flag \
	    state draw="$WORK/$look.ppm" > "$WORK/$look.log" 2>&1; then
		echo "FAIL: $look: the page was not drawn"
		status=1
	fi
done

# Each block of the accent has marks in a colour that reads on it.
/usr/bin/python3 - "$WORK/light.ppm" "$WORK/dark.ppm" <<'EOF' || status=1
import sys

ACCENT = (0x2f, 0x7c, 0xf6)
LEAST_CONTRAST = 3.0    # of the ink at the middle of a stroke
LEAST_MARKS = 20        # pixels of it in a block
LEAST_SIDE = 40         # a block's least width and height
CORNER = 8              # left out at a block's edges: its round corners
BLOCKS = 7              # the display, and two sizes, scales and angles


def luminance(color):
    channels = []
    for value in color:
        value /= 255.0
        if value <= 0.04045:
            channels.append(value / 12.92)
        else:
            channels.append(((value + 0.055) / 1.055) ** 2.4)
    return 0.2126 * channels[0] + 0.7152 * channels[1] + 0.0722 * channels[2]


def contrast(first, second):
    light, dark = sorted((luminance(first), luminance(second)), reverse=True)
    return (light + 0.05) / (dark + 0.05)


def blocks(pixels, width, height):
    """The boxes of the areas of the accent, from the top."""
    accent = bytes(ACCENT)
    left = {at for at in range(width * height) if pixels[3 * at:3 * at + 3] == accent}
    found = []
    while left:
        first = left.pop()
        waiting = [first]
        x0 = x1 = first % width
        y0 = y1 = first // width
        while waiting:
            at = waiting.pop()
            x, y = at % width, at // width
            x0, x1, y0, y1 = min(x0, x), max(x1, x), min(y0, y), max(y1, y)
            for near in (at - 1, at + 1, at - width, at + width):
                if near in left:
                    left.remove(near)
                    waiting.append(near)
        if x1 - x0 >= LEAST_SIDE and y1 - y0 >= LEAST_SIDE:
            found.append((y0, x0, y1, x1))
    return sorted(found)


failed = 0
for path in sys.argv[1:]:
    with open(path, 'rb') as stream:
        magic, size, depth, pixels = stream.read().split(b'\n', 3)
    width, height = (int(word) for word in size.split())
    look = path.rsplit('/', 1)[1][:-4]
    found = blocks(pixels, width, height)
    if len(found) != BLOCKS:
        print('FAIL: %s: %d blocks of the accent, not %d' % (look, len(found), BLOCKS))
        failed = 1
    for y0, x0, y1, x1 in found:
        marks = 0
        for y in range(y0 + CORNER, y1 - CORNER):
            for x in range(x0 + CORNER, x1 - CORNER):
                at = 3 * (y * width + x)
                if contrast(pixels[at:at + 3], ACCENT) >= LEAST_CONTRAST:
                    marks += 1
        verdict = 'ok'
        if marks < LEAST_MARKS:
            verdict = 'FAIL'
            failed = 1
        print('%s: %s: block at %d,%d of %dx%d: %d pixels read' % (verdict, look, x0, y0, x1 - x0 + 1, y1 - y0 + 1, marks))
sys.exit(failed)
EOF

# The outcome.
if [ "$status" -ne 0 ]; then
	echo "settings-display-selected: FAIL"
	exit 1
fi
echo "settings-display-selected: PASS"
