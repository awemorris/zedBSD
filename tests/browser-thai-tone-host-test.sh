#!/bin/sh
# Checks on the Linux host that the browser draws a tone mark of Thai and Lao clear of the vowel mark under it: in a
# page's text, a canvas (filled and stroked) and SVG text, the top of the ink of a syllable with both marks is higher
# than that of the same consonant with the tone mark alone, by what the font's own layout asks for (within a pixel or
# a few).  A tone mark with nothing above the consonant, or with a vowel below it, is not moved, and one that stands
# upright in a vertical line is drawn as it is alone.
# Last line: browser-thai-tone-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-thai-tone-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-thai-tone}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-thai-tone-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0
ROW = 300
SIZE = 100

def references(text):
    return "".join("&#x%04X;" % ord(c) for c in text)

def draw(name, body, height, script=""):
    path = os.path.join(work, name)
    with open(path + ".html", "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><body style="margin:0;background:#fff;color:#000">%s'
                  '<script>%s</script>' % (body, script))
    result = subprocess.run([browser, "--render", "--output=" + path + ".ppm", "--width=300", "--height=%d" % height,
                             path + ".html"], capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-400:]))
        sys.exit(1)
    with open(path + ".ppm", "rb") as file:
        magic, size, depth, pixels = file.read().split(b"\n", 3)
    return pixels

def top(pixels, row):
    """The first line with ink of a row of ROW lines, counted from the row's first."""
    line = 300 * 3
    for y in range(ROW):
        at = (row * ROW + y) * line
        if min(pixels[at:at + line]) < 128:
            return y
    return None

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

# A syllable, the one with its tone mark alone, and how far the mark is raised at 100 pixels (least, most).
cases = [
    ("thai long i", "\u0e17\u0e35\u0e48", "\u0e17\u0e48", 20, 28),
    ("thai short i", "\u0e17\u0e34\u0e49", "\u0e17\u0e49", 17, 28),
    ("thai uee", "\u0e19\u0e37\u0e49", "\u0e19\u0e49", 20, 28),
    ("thai mai han-akat", "\u0e19\u0e31\u0e49", "\u0e19\u0e49", 17, 28),
    ("thai cancelled i", "\u0e19\u0e34\u0e4c", "\u0e19\u0e4c", 17, 28),
    ("thai am", "\u0e19\u0e49\u0e33", "\u0e19\u0e49", 20, 28),
    ("lao long i", "\u0e97\u0eb5\u0ec8", "\u0e97\u0ec8", 22, 34),
    ("lao am", "\u0e99\u0ec9\u0eb3", "\u0e99\u0ec9", 20, 34),
    ("thai vowel below", "\u0e19\u0e39\u0e49", "\u0e19\u0e49", 0, 0),
    ("thai aa after", "\u0e19\u0e49\u0e32", "\u0e19\u0e49", 0, 0),
]

def compare(where, pixels):
    for index, (name, raised, plain, least, most) in enumerate(cases):
        moved = top(pixels, index * 2 + 1) - top(pixels, index * 2)
        check(least <= moved <= most, "%s in %s: raised by %d (%d to %d)" % (name, where, moved, least, most))

texts = [text for case in cases for text in (case[1], case[2])]
height = ROW * len(texts)

# The page's text.
compare("a page", draw("page", "".join('<div style="height:%dpx;font:%dpx/%dpx sans-serif">%s</div>'
        % (ROW, SIZE, ROW, references(text)) for text in texts), height))

# A canvas, filled and stroked (the stroke takes the outlines).
canvas = '<canvas id="c" width="300" height="%d" style="display:block"></canvas>' % height
script = ('const x = document.getElementById("c").getContext("2d"); x.font = "%dpx sans-serif"; x.lineWidth = 2;'
          '%s.forEach((t, i) => x.%%s(t, 20, i * %d + 200));' % (SIZE, [text for text in texts], ROW))
compare("a canvas", draw("fill", canvas, height, script % "fillText"))
compare("a canvas's stroke", draw("stroke", canvas, height, script % "strokeText"))

# SVG text.
compare("SVG", draw("svg", '<svg width="300" height="%d" style="display:block">%s</svg>' % (height,
        "".join('<text x="20" y="%d" font-size="%d">%s</text>' % (index * ROW + 200, SIZE, references(text))
        for index, text in enumerate(texts))), height))

# Standing upright in a vertical line, a mark is the one it is in an element of its own.
style = '<div style="writing-mode:vertical-rl;text-orientation:upright;font:%dpx sans-serif;height:%dpx">' % (SIZE, ROW)
whole = draw("upright", style + references("\u0e17\u0e35\u0e48") + "</div>", ROW)
apart = draw("apart", style + references("\u0e17\u0e35") + "<span>" + references("\u0e48") + "</span></div>", ROW)
check(whole == apart, "a standing tone mark is drawn as it is alone")

print("browser-thai-tone-host-test: " + ("PASS" if failures == 0 else "FAIL (%d)" % failures))
sys.exit(1 if failures else 0)
PY
