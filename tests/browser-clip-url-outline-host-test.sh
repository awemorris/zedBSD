#!/bin/sh
# A clip-path url() of a <clipPath> that shows one path, polygon or polyline clips by its outline, as path() does:
#   the same curve as path() and url() paints the same pixels;
#   a path with a transform, in the box's units, paints what the path() written out does (edges within 2 of 255);
#   clip-rule: evenodd leaves the inside of a double square clear;
#   a <clipPath> of two shapes paints as before (the digest of its picture);
#   a point inside the shape's rectangle but outside the shape hits what is under it.
# Last line: browser-clip-url-outline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-url-outline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-clip-url-outline}
name=browser-clip-url-outline-host-test
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=$(cd "$work" && pwd)

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import hashlib, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
SIDE = 260
failed = 0

def paint(name, clip, defs='', extra=''):
    page = '%s/%s.html' % (work, name)
    with open(page, 'w') as out:
        out.write('<!doctype html><body style="margin:0"><div style="width:200px;height:100px;background:#000;%sclip-path:%s"></div>'
                  '<svg width=0 height=0>%s</svg>' % (extra, clip.replace('"', '&quot;'), defs))
    picture = '%s/%s.ppm' % (work, name)
    subprocess.run([browser, '--run', '--settle-ms=200', '--width=%d' % SIDE, '--height=%d' % SIDE, '--output=' + picture, page],
                   timeout=60, capture_output=True, check=True)
    with open(picture, 'rb') as data:
        return data.read()[-SIDE * SIDE * 3:]

def check(label, good, detail=''):
    global failed
    print('%s %s %s' % ('PASS' if good else 'FAIL', label, detail))
    failed += not good

def differing(left, right):
    return max(abs(a - b) for a, b in zip(left, right))

# The same curve written as path() and as a path in a <clipPath>.
CURVE = 'M20 50C100 0 100 0 180 50C100 100 100 100 20 50'
written = paint('curve-path', 'path("%s")' % CURVE)
named = paint('curve-url', 'url(#c)', '<clipPath id=c><path d="%s"/></clipPath>' % CURVE)
check('same-pixels', written == named, 'largest difference %d' % differing(written, named))

# A path in the box's units (200 by 100) with a transform of its own, and the path() that says the same in pixels.
UNIT = 'M0.1 0.5C0.5 0.0 0.5 0.0 0.9 0.5C0.5 1.0 0.5 1.0 0.1 0.5'
PIXELS = 'M30 50C110 0 110 0 190 50C110 100 110 100 30 50'
written = paint('unit-path', 'path("%s")' % PIXELS)
named = paint('unit-url', 'url(#c)', '<clipPath id=c clipPathUnits="objectBoundingBox"><path transform="translate(0.05 0)" d="%s"/></clipPath>' % UNIT)
check('units-and-transform', differing(written, named) <= 2, 'largest difference %d' % differing(written, named))

# The <clipPath>'s own transform, then the path's.
written = paint('moved-path', 'path("M25 15L145 15L85 75Z")')
named = paint('moved-url', 'url(#c)', '<clipPath id=c transform="translate(10 0)"><polygon transform="scale(1.5)" points="10,10 90,10 50,50"/></clipPath>')
check('transforms', differing(written, named) <= 2, 'largest difference %d' % differing(written, named))

# Two squares in one path, of which clip-rule: evenodd leaves the inner one clear.
SQUARES = 'M10 10H110V90H10Z M30 30H90V70H30Z'
named = paint('evenodd', 'url(#c)', '<clipPath id=c><path clip-rule="evenodd" d="%s"/></clipPath>' % SQUARES)
got = [named[(y * SIDE + x) * 3] for x, y in ((20, 50), (60, 50), (100, 50), (60, 20), (150, 50))]
check('evenodd', got == [0, 255, 0, 0, 255], str(got))
named = paint('evenodd-inherited', 'url(#c)', '<clipPath id=c clip-rule="evenodd"><path d="%s"/></clipPath>' % SQUARES)
got = [named[(y * SIDE + x) * 3] for x, y in ((20, 50), (60, 50), (100, 50))]
check('evenodd-inherited', got == [0, 255, 0], str(got))

# Two shapes: the clipPath draws them, as it did.
named = paint('two-shapes', 'url(#c)', '<clipPath id=c><path d="M10 10L100 10L55 90Z"/><path d="M90 10L190 30L120 90Z"/></clipPath>')
digest = hashlib.sha256(named).hexdigest()[:16]
check('two-shapes', digest == '6887cee62a83a95f', digest)

# A point inside the shape's rectangle but outside the shape.
page = '%s/hit.html' % work
with open(page, 'w') as out:
    out.write('<!doctype html><body style="margin:0"><div id=under style="position:absolute;left:0;top:0;width:200px;height:100px"></div>'
              '<div id=over style="position:absolute;left:0;top:0;width:200px;height:100px;background:#000;clip-path:url(#c)"></div>'
              '<svg width=0 height=0><clipPath id=c><polygon points="0,0 200,0 100,100"/></clipPath></svg>'
              '<script>console.log("CHK", document.elementFromPoint(100, 20).id, document.elementFromPoint(20, 80).id, document.elementFromPoint(180, 80).id);</script>')
run = subprocess.run([browser, '--run', '--settle-ms=200', '--width=300', '--height=200', page], timeout=60, capture_output=True, text=True, check=True)
lines = [line for line in run.stdout.splitlines() if 'CHK' in line]
check('hit', len(lines) == 1 and lines[0].split()[-3:] == ['over', 'under', 'under'], lines)

sys.exit(failed != 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
