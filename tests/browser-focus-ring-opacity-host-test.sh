#!/bin/sh
# The focus ring of a control is as see-through as the control: none for one of
# opacity 0 (itself or a box around it), which a page lays over a look of its own.
# Last line: browser-focus-ring-opacity-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-focus-ring-opacity-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-focus-ring-opacity}
name=browser-focus-ring-opacity-host-test
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failed = 0

def blue(name, outer, inner):
    """The strength of the ring's blue at the left of the box (0: white)."""
    page = '%s/%s.html' % (work, name)
    with open(page, 'w') as out:
        out.write('<!doctype html><body style="margin:20px"><div style="width:40px;%s"><input type=checkbox style="width:40px;height:40px;margin:0;display:block;%s"></div>' % (outer, inner))
    picture = '%s/%s.ppm' % (work, name)
    subprocess.run([browser, '--run', '--settle-ms=300', '--width=200', '--height=100', '--key=Tab', '--output=' + picture, page], timeout=60, capture_output=True)
    data = open(picture, 'rb').read()
    parts = data.split(None, 4)
    width = int(parts[1])
    pixels = data[-width * int(parts[2]) * 3:]
    return max(255 - pixels[(40 * width + x) * 3] for x in range(12, 20))

for name, outer, inner, low, high in (
        ('plain', '', '', 200, 255),
        ('half', '', 'opacity:.5', 80, 150),
        ('none', '', 'opacity:0', 0, 0),
        ('around', 'opacity:0', '', 0, 0)):
    got = blue(name, outer, inner)
    good = low <= got <= high
    print('%s %s %d' % ('PASS' if good else 'FAIL', name, got))
    failed += not good
sys.exit(failed != 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
