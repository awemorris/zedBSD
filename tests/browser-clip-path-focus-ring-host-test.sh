#!/bin/sh
# Checks on the Linux host that what is drawn over the page for a box (the focus ring, the selection) is cut by the
# clip-path and the clip: rect() of the box and of those around it, as the box is.  Each case is a page with an input or a
# text 60 wide at its left, and how far right anything drawn reaches; a ring that is not cut reaches 63.
# Last line: browser-clip-path-focus-ring-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-path-focus-ring-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-clip-path-focus-ring.XXXXXX")}
name=browser-clip-path-focus-ring-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1:4]
INPUT = '<input autofocus style="%s">'
CASES = [
    ("no clip", INPUT % "", 63),
    ("a clip-path around", '<div style="width:60px;height:40px;clip-path:inset(0 30px 0 0)">' + INPUT % "" + '</div>', 30),
    ("a clip-path around, two boxes up", '<div style="width:60px;height:40px;clip-path:inset(0 30px 0 0)"><div>' + INPUT % "" + '</div></div>', 30),
    ("the box's own clip-path", INPUT % "clip-path:inset(0 20px 0 0)", 40),
    ("a circle", '<div style="width:60px;height:40px;clip-path:circle(20px at 20px 15px)">' + INPUT % "" + '</div>', 40),
    ("a polygon", '<div style="width:60px;height:40px;clip-path:polygon(0 0,30px 0,30px 40px,0 40px)">' + INPUT % "" + '</div>', 30),
    ("clip: rect()", '<div style="position:absolute;width:60px;height:40px;clip:rect(0,30px,40px,0)">' + INPUT % "" + '</div>', 30),
    ("a clipped span", '<span style="clip-path:inset(0 30px 0 0)">' + INPUT % "" + '</span>', 30),
    ("a clip-path and an overflow", '<div style="width:50px;height:40px;overflow:hidden;clip-path:inset(0 10px 0 0)">' + INPUT % "" + '</div>', 40),
    ("a scaled clip-path", '<div style="width:60px;height:40px;clip-path:inset(0 20px 0 0);transform:scale(.5);transform-origin:0 0">' + INPUT % "" + '</div>', 20),
    ("a turned clip-path", '<div style="width:60px;height:60px;clip-path:inset(0 0 0 20px);transform:rotate(180deg)">' + INPUT % "" + '</div>', 40),
    ("a selection", '<div id="text" style="width:60px;height:30px;font-size:30px;clip-path:inset(0 30px 0 0);color:transparent">MMMM</div>', 30),
]

failures = 0
for index, (what, body, wanted) in enumerate(CASES):
    page = os.path.join(work, "page-%d.html" % index)
    with open(page, "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}input{display:block;box-sizing:border-box;width:60px;'
                  'height:30px;border:0;padding:0;background:#ccc}span input{display:inline-block;vertical-align:top}</style>' + body +
                  '<script>if(window.text)getSelection().selectAllChildren(text)</script>')
    picture = os.path.join(work, "page-%d.ppm" % index)
    subprocess.run([browser, "--render", "--settle-ms=300", "--width=100", "--height=80", "--output=" + picture, page],
                   check=True, timeout=60, stdout=subprocess.DEVNULL)
    with open(picture, "rb") as data:
        assert data.readline().strip() == b"P6"
        width, height = map(int, data.readline().split())
        data.readline()
        pixels = data.read()
    reach = max([at % width + 1 for at in range(width * height) if min(pixels[3 * at:3 * at + 3]) < 250], default=0)
    good = reach == wanted
    print("%s: %s (reaches %d, expected %d)" % ("ok" if good else "FAIL", what, reach, wanted))
    failures += not good
print("%s: %s" % (name, "PASS" if failures == 0 else "FAIL (%d)" % failures))
sys.exit(failures != 0)
PY
