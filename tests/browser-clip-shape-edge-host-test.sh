#!/bin/sh
# The edge of a clip-path's shape is as strong as the part of the pixel it covers: a polygon() that ends in the middle
# of a pixel paints half of it, once (not half of a half where the shape touches the rectangle around it).
# Last line: browser-clip-shape-edge-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-shape-edge-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-clip-shape-edge}
name=browser-clip-shape-edge-host-test
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failed = 0
SQUARE = '10.5px 10.5px, 60.5px 10.5px, 60.5px 60.5px, 10.5px 60.5px'
for name, clip in (
        ('polygon', 'polygon(%s)' % SQUARE),
        ('path', 'path("M10.5 10.5H60.5V60.5H10.5Z")'),
        ('shape', 'shape(from 10.5px 10.5px, hline to 60.5px, vline to 60.5px, hline to 10.5px, close)'),
        ('url', 'url(#c)')):
    page = '%s/%s.html' % (work, name)
    with open(page, 'w') as out:
        out.write('<!doctype html><body style="margin:0"><div style="width:100px;height:100px;background:#000;clip-path:%s"></div>'
                  '<svg width=0 height=0><clipPath id=c><polygon points="%s"/></clipPath></svg>' % (clip.replace('"', '&quot;'), SQUARE.replace('px', '')))
    picture = '%s/%s.ppm' % (work, name)
    subprocess.run([browser, '--run', '--settle-ms=200', '--width=120', '--height=120', '--output=' + picture, page], timeout=60, capture_output=True)
    data = open(picture, 'rb').read()
    pixels = data[-120 * 120 * 3:]
    got = [pixels[(y * 120 + x) * 3] for x, y in ((10, 30), (60, 30), (30, 10), (30, 60), (30, 30), (9, 30), (61, 30))]
    good = all(120 <= one <= 135 for one in got[:4]) and got[4:] == [0, 255, 255]
    print('%s %s %s' % ('PASS' if good else 'FAIL', name, got))
    failed += not good
sys.exit(failed != 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
