#!/bin/sh
# Checks on the Linux host that the thumb which shows a scroller's place is a part of the scroller's box: it is as
# see-through as the box and the boxes around it, a box that is not seen shows none, and a filter, a transform and a
# clip-path around it work on it.  Each case is a white scroller 100 wide at the page's corner that a wheel moves, and
# how dark its darkest pixel is, and how far right the first one is.
# Last line: browser-scroll-thumb-effects-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-thumb-effects-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-thumb-effects}
name=browser-scroll-thumb-effects-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1:4]

# The name, the style of the box around, the scroller's own, the least and the most dark (255: black), and the left of the thumb.
CASES = [
    ("plain", "", "", 80, 95, 92),
    ("half", "", "opacity:.5", 40, 48, 92),
    ("none", "", "opacity:0", 0, 0, None),
    ("half around", "opacity:.5", "", 40, 48, 92),
    ("half twice", "opacity:.5", "opacity:.5", 19, 25, 92),
    ("none around", "opacity:0", "", 0, 0, None),
    ("hidden", "", "visibility:hidden", 0, 0, None),
    ("a filter to nothing", "", "filter:opacity(0)", 0, 0, None),
    ("a filter around", "filter:opacity(.5)", "", 40, 48, 92),
    ("a filter and an opacity", "filter:opacity(.5)", "opacity:.5", 19, 25, 92),
    ("mirrored and half", "transform:scaleX(-1) rotate(.001deg);opacity:.5", "", 40, 48, 2),
    ("a mirroring that filters", "transform:scaleX(-1) rotate(.001deg);filter:opacity(.5)", "", 40, 48, 2),
    ("scaled and filtered", "transform:scale(.5);transform-origin:0 0;filter:opacity(.5)", "", 40, 48, 46),
    ("a clip-path", "", "clip-path:inset(0 20px 0 0)", 0, 0, None),
]

failures = 0
for index, (what, outer, inner, least, most, left) in enumerate(CASES):
    page = os.path.join(work, "page-%d.html" % index)
    with open(page, "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}#around{width:100px;height:100px}'
                  '#box{width:100px;height:100px;overflow-y:scroll}#box div{height:400px}</style>'
                  '<div id="around" style="%s"><div id="box" style="%s"><div></div></div></div><script>'
                  'box.scrollTo({top:50,behavior:"smooth"});box.addEventListener("scrollend",function(){console.log("at "+box.scrollTop)})'
                  '</script>' % (outer, inner))
    picture = os.path.join(work, "page-%d.ppm" % index)
    ran = subprocess.run([browser, "--run", "--threads", "--settle-ms=600", "--width=200", "--height=150", "--output=" + picture, page],
                         check=True, timeout=60, capture_output=True, text=True)
    with open(picture, "rb") as data:
        assert data.readline().strip() == b"P6"
        width, height = map(int, data.readline().split())
        data.readline()
        pixels = data.read()
    dark = 255 - min(pixels)
    first = min([at % width for at in range(width * height) if min(pixels[3 * at:3 * at + 3]) < 250], default=None)
    good = "at 50" in ran.stdout + ran.stderr and least <= dark <= most and first == left
    print("%s: %s (dark %d from %s, expected %d to %d from %s)" % ("ok" if good else "FAIL", what, dark, first, least, most, left))
    failures += not good
print("%s: %s" % (name, "PASS" if failures == 0 else "FAIL (%d)" % failures))
sys.exit(failures != 0)
PY
