#!/bin/sh
# A backdrop-filter on a box with a mask (a shaped clip-path or a mask-image) filters the page under it, as much as
# the mask covers each pixel:
#   invert(1) in a polygon(): inside the inverse of the page, outside the page;
#   invert(1) under a mask-image gradient: full at the top, half at the middle, nothing at the bottom;
#   under a transparent mask: the page;
#   a mask on a box with no backdrop paints as before (the digest of its picture);
#   opacity: 0.5 as well: half at the top, a quarter at the middle.
# Last line: browser-backdrop-mask-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-backdrop-mask-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-backdrop-mask}
name=browser-backdrop-mask-host-test
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=$(cd "$work" && pwd)

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import hashlib, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
WIDE, TALL = 200, 180
failed = 0

# A page red on the left and white on the right, and a box of 100 by 100 at (50, 40) over both.
def paint(label, style):
    page = '%s/%s.html' % (work, label)
    with open(page, 'w') as out:
        out.write('<!doctype html><body style="margin:0"><div style="position:absolute;left:0;top:0;width:100px;height:%dpx;background:#f00"></div>'
                  '<div style="position:absolute;left:50px;top:40px;width:100px;height:100px;%s"></div>' % (TALL, style))
    picture = '%s/%s.ppm' % (work, label)
    subprocess.run([browser, '--run', '--settle-ms=200', '--width=%d' % WIDE, '--height=%d' % TALL, '--output=' + picture, page],
                   timeout=60, capture_output=True, check=True)
    with open(picture, 'rb') as data:
        return data.read()[-WIDE * TALL * 3:]

def at(pixels, x, y):
    return tuple(pixels[(y * WIDE + x) * 3:(y * WIDE + x) * 3 + 3])

def check(label, good, detail=''):
    global failed
    print('%s %s %s' % ('PASS' if good else 'FAIL', label, detail))
    failed += not good

def near(got, want, slack):
    return all(abs(g - w) <= slack for g, w in zip(got, want))

# A polygon: inside the inverse of the page (cyan over red, black over white), outside the page.
pixels = paint('polygon', 'backdrop-filter:invert(1);clip-path:polygon(10px 10px,90px 10px,90px 90px,10px 90px)')
got = [at(pixels, x, y) for x, y in ((70, 90), (130, 90), (55, 90), (145, 90), (70, 45), (130, 135))]
want = [(0, 255, 255), (0, 0, 0), (255, 0, 0), (255, 255, 255), (255, 0, 0), (255, 255, 255)]
check('polygon', got == want, str(got))

# A gradient: full at the top, half at the middle, nothing at the bottom.
GRADIENT = 'backdrop-filter:invert(1);mask-image:linear-gradient(#000,transparent)'
pixels = paint('gradient', GRADIENT)
got = [at(pixels, 130, y)[0] for y in (41, 90, 138)]
check('gradient white', got[0] <= 6 and abs(got[1] - 127) <= 4 and got[2] >= 249, str(got))
got = [at(pixels, 70, y) for y in (41, 90, 138)]
check('gradient red', near(got[0], (0, 255, 255), 6) and near(got[1], (127, 127, 127), 4) and near(got[2], (255, 0, 0), 6), str(got))

# A transparent mask leaves the page.
plain = paint('page', '')
pixels = paint('transparent', 'backdrop-filter:invert(1);mask-image:linear-gradient(transparent,transparent)')
check('transparent', pixels == plain)

# No backdrop: as it was.
pixels = paint('no-backdrop', 'background:#00f;mask-image:linear-gradient(#000,transparent);clip-path:polygon(0 0,100px 0,50px 100px)')
pixels_digest = hashlib.sha256(pixels).hexdigest()[:16]
check('no-backdrop', pixels_digest == 'e4820d3ae9fe6e13', pixels_digest)

# An opacity as well halves what the mask lets through.
pixels = paint('faded', GRADIENT + ';opacity:0.5')
got = [at(pixels, 130, y)[0] for y in (41, 90)]
check('faded', abs(got[0] - 127) <= 4 and abs(got[1] - 191) <= 4, str(got))

sys.exit(failed != 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
