#!/bin/sh
# Checks on the Linux host that the lengths of filter, backdrop-filter and
# text-shadow blurs grow with a transform: scale(): a scaled element is drawn
# as one made that large from the start.
#   each case is drawn scaled and drawn large, and the two pictures compared:
#     blur() and drop-shadow() of the box, of a child of a scaled box (placed
#     or not), of nested scales, with will-change, and backdrop-filter;
#   a scale of one axis moves a drop-shadow along that axis alone;
#   a turned and scaled box blurs as the large one turned;
#   a text-shadow's blur reaches as far out as the large text's.
# Last line: browser-filter-scale-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-filter-scale-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-filter-scale}
python=${PYTHON:-/usr/bin/python3}
name=browser-filter-scale-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
SIZE = 300
failed = 0

# Draws a page and gives its pixels (RGB bytes, row by row).
def draw(name, style, body):
    page = os.path.join(work, name + ".html")
    with open(page, "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}%s</style><body>%s' % (style, body))
    picture = os.path.join(work, name + ".ppm")
    if os.path.exists(picture):
        os.truncate(picture, 0)
    result = subprocess.run([browser, "--render", "--width=%d" % SIZE, "--height=%d" % SIZE, "--output=" + picture, page],
                            capture_output=True, text=True, errors="replace", timeout=60)
    with open(os.path.join(work, name + ".log"), "w") as out:
        out.write(result.stdout + result.stderr)
    with open(picture, "rb") as data:
        pixels = data.read()[-SIZE * SIZE * 3:]
    if result.returncode != 0 or len(pixels) != SIZE * SIZE * 3:
        raise SystemExit("%s was not drawn" % name)
    return pixels

def report(label, good, detail):
    global failed
    print("%s %s (%s)" % ("PASS" if good else "FAIL", label, detail))
    if not good:
        failed += 1

# The smallest box of the pixels a test holds of: left, top, right and bottom edges.
def extent(pixels, holds):
    xs = []
    ys = []
    for y in range(SIZE):
        for x in range(SIZE):
            at = (y * SIZE + x) * 3
            if holds(pixels[at], pixels[at + 1], pixels[at + 2]):
                xs.append(x)
                ys.append(y)
    if not xs:
        return (0, 0, 0, 0)
    return (min(xs), min(ys), max(xs) + 1, max(ys) + 1)

def inked(r, g, b):
    return r < 255 or g < 255 or b < 255

def red(r, g, b):
    return r > 200 and g < 50 and b < 50

# Two pictures of one thing: no channel of any pixel apart by more than the slack, and not a blank page.
def same(label, scaled, large, slack=4):
    worst = 0
    over = 0
    for one, other in zip(scaled, large):
        apart = abs(one - other)
        worst = max(worst, apart)
        if apart > slack:
            over += 1
    drawn = extent(large, inked) != (0, 0, 0, 0)
    report(label, over == 0 and drawn, "worst %d, %d channels over %d" % (worst, over, slack))

# The 40px box the cases scale about its middle, and the 120px box that scale(3) makes of it.
SMALL = "position:absolute;left:100px;top:100px;width:40px;height:40px;"
LARGE = "position:absolute;left:60px;top:60px;width:120px;height:120px;"
INK = "background:#000;"

def box(style, inside=""):
    return '<div style="%s">%s</div>' % (style, inside)

blurred = draw("large-blur", "", box(LARGE + INK + "filter:blur(12px)"))
same("blur", draw("blur", "", box(SMALL + INK + "filter:blur(4px);transform:scale(3)")), blurred)

same("drop-shadow",
     draw("shadow", "", box(SMALL + INK + "filter:drop-shadow(10px 5px 2px red);transform:scale(3)")),
     draw("large-shadow", "", box(LARGE + INK + "filter:drop-shadow(30px 15px 6px red)")))

same("blur of a placed child",
     draw("child", "", box(SMALL + "transform:scale(3)",
                           box("position:absolute;left:0;top:0;width:40px;height:40px;" + INK + "filter:blur(4px)"))),
     blurred)

same("blur of a static child",
     draw("static-child", "", box(SMALL + "transform:scale(3)", box("width:40px;height:40px;" + INK + "filter:blur(4px)"))),
     blurred)

stripe = box("position:absolute;left:0;top:115px;width:300px;height:10px;" + INK)
same("backdrop-filter",
     draw("backdrop", "", stripe + box(SMALL + "backdrop-filter:blur(4px);transform:scale(3)")),
     draw("large-backdrop", "", stripe + box(LARGE + "backdrop-filter:blur(12px)")))

same("blur with will-change",
     draw("will-change", "", box(SMALL + INK + "filter:blur(4px);transform:scale(3);will-change:transform")), blurred)

same("blur of nested scales",
     draw("nested", "", box(SMALL + "transform:scale(2)",
                            box("width:40px;height:40px;" + INK + "filter:blur(4px);transform:scale(1.5)"))),
     blurred)

# scale(3, 1) puts the box at 60..180 by 100..140, and its shadow 30px to the right and 5px down.
wide = draw("wide", "", box(SMALL + INK + "filter:drop-shadow(10px 5px 0 red);transform:scale(3, 1)"))
shadow = extent(wide, red)
report("drop-shadow of a scale of one axis", shadow == (90, 105, 210, 145), "red from %d,%d to %d,%d" % shadow)

same("blur of a turned scale",
     draw("turned", "", box(SMALL + INK + "filter:blur(4px);transform:rotate(45deg) scale(3)")),
     draw("large-turned", "", box(LARGE + INK + "filter:blur(12px);transform:rotate(45deg)")), 14)

# How far a text-shadow reaches out past the text alone, on each side.
def reach(prefix, style, shadow_style):
    alone = extent(draw(prefix + "-text", "", box(style, "ab")), inked)
    shaded = extent(draw(prefix + "-text-shadow", "", box(style + ";" + shadow_style, "ab")), inked)
    return (alone[0] - shaded[0], alone[1] - shaded[1], shaded[2] - alone[2], shaded[3] - alone[3])

small = reach("small", SMALL + "font:30px/40px sans-serif;white-space:nowrap;transform:scale(3)", "text-shadow:0 0 4px #000")
large = reach("large", LARGE + "font:90px/120px sans-serif;white-space:nowrap", "text-shadow:0 0 12px #000")
close = all(abs(one - other) <= 3 for one, other in zip(small, large)) and min(large) > 0
report("text-shadow reach", close, "scaled %s, large %s" % (small, large))

print("%d failed" % failed)
sys.exit(1 if failed else 0)
PY
status=$?
if [ $status -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
