#!/bin/sh
# Checks the colors form controls take while the pointer is on them and while they are pressed, in
# the light and the dark scheme: buttons, fields, selects, checkboxes, radio buttons and sliders the
# page does not style, and that those it styles and disabled ones keep theirs.
# Last line: browser-controls-pointer-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-controls-pointer-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-controls-pointer-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/browser-controls-pointer}
mkdir -p "$work" || exit 1
if BROWSER="$browser" timeout 300 /usr/bin/python3 -I - "$work" <<'PY'
import os, subprocess, sys

work = sys.argv[1]
browser = os.environ['BROWSER']
# A control, the point looked at (in it), and its colors in the light and the dark scheme: at rest, hovered, pressed.  The colors were read in Chromium.
FACE = (('efefef', 'e5e5e5', 'f5f5f5'), ('6b6b6b', '7b7b7b', '616161'))
BUTTON = (('767676', '4f4f4f', '8d8d8d'), ('6b6b6b', '7b7b7b', '616161'))
FIELD = (('767676', '4f4f4f', '8d8d8d'), ('858585', 'acacac', '6e6e6e'))
BLUE = (('0075ff', '005cc8', '3793ff'), ('99c8ff', 'd1e6ff', '61a9ff'))
ACCENT = (('a03080', '75235d', 'c642a0'),) * 2
DISABLED = (('eeeeee',) * 3, ('363636',) * 3)
RED = (('ff0000',) * 3,) * 2
CASES = [
    ('<button %s></button>', 20, 20, FACE), ('<button %s></button>', 20, 0, BUTTON), ('<input type=submit value="" %s>', 20, 20, FACE),
    ('<select %s></select>', 20, 0, FIELD), ('<textarea readonly %s></textarea>', 20, 0, (FIELD[0][:2], FIELD[1][:2])), ('<input %s>', 20, 0, (FIELD[0][:2], FIELD[1][:2])),
    ('<input type=checkbox %s>', 20, 0, FIELD), ('<input type=checkbox checked %s>', 5, 5, BLUE), ('<input type=radio checked %s>', 20, 20, BLUE),
    ('<input type=range value=50 %s>', 20, 20, BLUE), ('<input type=checkbox checked style="accent-color: #a03080" %s>', 5, 5, ACCENT),
    ('<button disabled %s></button>', 20, 20, DISABLED), ('<select style="border-color: red" %s></select>', 5, 20, (('efefef',) * 3, ('6b6b6b',) * 3)),
    ('<select %s></select>', 5, 20, (('ffffff',) * 3, ('3b3b3b',) * 3)), ('<select multiple style="border-color: red" %s></select>', 5, 20, (('ffffff',) * 3, ('3b3b3b',) * 3)), ('<button style="background: red" %s></button>', 20, 20, RED), ('<input disabled %s>', 20, 0, ((), ('626262',)))
]
failed = 0
for dark, scheme in enumerate(('light', 'dark')):
    body = ''.join('<div style="left:%dpx">%s</div>' % (index * 50, markup % 'class=x') for index, (markup, _, _, _) in enumerate(CASES))
    page = os.path.join(work, scheme + '.html')
    with open(page, 'w') as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><meta name="color-scheme" content="%s"><style>body { margin: 0; } div { position: absolute; top: 0; }'
                  '.x { position: absolute; left: 0; top: 0; margin: 0; width: 40px; height: 40px; box-sizing: border-box; outline: none; }</style>%s' % (scheme, body))
    for index, (markup, x, y, colors) in enumerate(CASES):
        for state, want in enumerate(colors[dark]):
            left = index * 50 + 20
            steps = ('move:%d,90' % left, 'move:%d,20' % left, 'move:%d,20;down:%d,20' % (left, left))[state]
            picture = os.path.join(work, 'picture.ppm')
            subprocess.run([browser, '--run', '--settle-ms=100', '--width=850', '--height=100', '--steps=' + steps, '--output=' + picture, page],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60, check=True)
            with open(picture, 'rb') as data:
                pixels = data.read()[-850 * 100 * 3:]
            at = (y * 850 + index * 50 + x) * 3
            got = pixels[at:at + 3]
            good = max(abs(a - b) for a, b in zip(got, bytes.fromhex(want))) <= 2
            failed |= not good
            if not good:
                print('FAIL %s %s %s: %s, not %s' % (scheme, ('rest', 'hover', 'press')[state], markup % '', got.hex(), want))
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
