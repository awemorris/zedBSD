#!/bin/sh
# Checks on the Linux host how far a box and a picture are seen past their edges: a clip-path whose edges are far
# outside its box still cuts at the edges that are not, and an image larger than its content box (object-fit) is
# seen outside it where the overflow is visible, or as far as overflow-clip-margin says.  The extents are the ones
# Chromium draws, but for the 20px of the third, where its sums lose two pixels.
# Last line: browser-clip-reach-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-reach-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-clip-reach.XXXXXX")}
name=browser-clip-reach-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1:4]
CELL = 120

# A 60 by 60 box at (30, 30) of its cell, its style, and the extent (left, top, right, bottom) of what is seen of it.
BOXES = [
    ("clip-path:inset(-1e9px 0)", (30, 30, 90, 90)),
    ("clip-path:inset(-1e9px 10px)", (40, 30, 80, 90)),
    ("clip-path:inset(-1e9px 0 20px)", (30, 30, 90, 70)),
    ("clip-path:inset(0 -100vmax)", (30, 30, 90, 90)),
    ("clip-path:circle(1e9px)", (30, 30, 90, 90)),
    ("clip-path:ellipse(1e9px 1e9px)", (30, 30, 90, 90)),
    ("clip-path:inset(-1e9px 0 round 5px)", (30, 30, 90, 90)),
    ("clip-path:polygon(-1e9px 0,1e9px 0,1e9px 30px,-1e9px 30px)", (30, 30, 90, 60)),
    ("clip-path:inset(1e9px)", None),
]

# The same for a 60 by 60 image whose picture is 100 by 100.
IMAGES = [
    ("object-fit:none", (30, 30, 90, 90)),
    ("object-fit:none;overflow:visible", (10, 10, 110, 110)),
    ("object-fit:none;overflow:visible;object-position:0 0", (30, 30, 120, 120)),
    ("object-fit:none;overflow:visible;border-radius:20px", (10, 10, 110, 110)),
    ("object-fit:none;overflow:hidden", (30, 30, 90, 90)),
    ("object-fit:none;overflow-clip-margin:10px", (20, 20, 100, 100)),
    ("object-fit:none;padding:5px;margin:-5px;overflow-clip-margin:padding-box", (25, 25, 95, 95)),
    ("object-fit:cover;overflow:visible;width:30px", (15, 30, 75, 90)),
    ("overflow:visible", (30, 30, 90, 90)),
]
cases = [("div", style, extent) for style, extent in BOXES] + [("img", style, extent) for style, extent in IMAGES]

page = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}'
        'section{position:absolute;left:0;width:%dpx;height:%dpx;overflow:hidden}' % (CELL, CELL),
        'section>*{position:absolute;left:30px;top:30px;width:60px;height:60px}div{background:#080}</style>']
picture = ("data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='100' height='100'>"
           "<rect width='100' height='100' fill='green'/></svg>")
for index, (tag, style, extent) in enumerate(cases):
    page.append('<section style="top:%dpx"><%s style="%s"%s></%s></section>' %
                (index * CELL, tag, style, ' src="%s"' % picture if tag == "img" else "", tag))
with open(os.path.join(work, "page.html"), "w") as out:
    out.write("".join(page).replace("</img>", ""))

height = len(cases) * CELL
output = os.path.join(work, "page.ppm")
subprocess.run([browser, "--render", "--settle-ms=300", "--width=%d" % CELL, "--height=%d" % height, "--output=" + output,
                os.path.join(work, "page.html")], check=True, timeout=60, stdout=subprocess.DEVNULL)
with open(output, "rb") as data:
    data.readline()
    width, height = map(int, data.readline().split())
    data.readline()
    pixels = data.read()

failures = 0
for index, (tag, style, extent) in enumerate(cases):
    seen = [(x, y) for y in range(CELL) for x in range(CELL)
            if pixels[((index * CELL + y) * width + x) * 3] < 128]
    found = None
    if seen:
        found = (min(x for x, y in seen), min(y for x, y in seen), max(x for x, y in seen) + 1, max(y for x, y in seen) + 1)
    if found != extent:
        print("FAIL: %s %s: %s, expected %s" % (tag, style, found, extent))
        failures += 1
print("%s: %s (%d cases, %d failures)" % (name, "FAIL" if failures else "PASS", len(cases), failures))
sys.exit(1 if failures else 0)
PY
