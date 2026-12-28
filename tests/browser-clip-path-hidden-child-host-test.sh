#!/bin/sh
# Checks on the Linux host which shapes of a <clipPath> cut an HTML box that names it by clip-path: url(#id): one under
# display: none (a rule's, an attribute's or a style attribute's) or visibility: hidden cuts nothing out, a clipPath
# with no other shape hides the box, and a clipPath that is itself under display: none does not clip.  A shape a script
# hides later goes from the clip too.  The expected spans are the ones Chromium draws.
# Last line: browser-clip-path-hidden-child-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-path-hidden-child-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-clip-path-hidden-child.XXXXXX")}
name=browser-clip-path-hidden-child-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1:4]
FIRST = '<rect width="20" height="40"/>'
SECOND = '<rect x="40" width="20" height="40" %s/>'

# What it checks, the clipPath's attributes, what is in it, and the columns of the box (80 wide) that show.
CASES = [
    ("two shapes side by side", "", FIRST + '<rect x="20" width="40" height="40"/>', [(0, 60)]),
    ("style display: none", "", FIRST + SECOND % 'style="display:none"', [(0, 20)]),
    ("attribute display", "", FIRST + SECOND % 'display="none"', [(0, 20)]),
    ("rule display: none", "", FIRST + SECOND % 'class="none"', [(0, 20)]),
    ("rule visibility: hidden", "", FIRST + SECOND % 'class="hidden"', [(0, 20)]),
    ("attribute visibility", "", FIRST + SECOND % 'visibility="hidden"', [(0, 20)]),
    ("text under display: none", "", FIRST + '<text y="30" class="none">abc</text>', [(0, 20)]),
    ("a use under display: none", "", FIRST + '<use href="#shape" class="none"/>', [(0, 20)]),
    ("no shape left", "", '<rect width="20" height="40" class="none"/>', []),
    ("the clipPath under display: none", 'class="none"', FIRST, [(0, 80)]),
    ("the clipPath hidden", 'class="hidden"', FIRST, []),
    ("a shape visible again", 'class="hidden"', '<rect width="20" height="40" style="visibility:visible"/>', [(0, 20)]),
    ("a shape hidden later", "", FIRST + SECOND % 'id="later"', [(0, 20)]),
]

page = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}.none{display:none}.hidden{visibility:hidden}',
        '.box{position:absolute;left:0;width:80px;height:40px;background:#080}</style>',
        '<svg width="0" height="0" style="position:absolute"><defs><rect id="shape" x="40" width="20" height="40"/>']
for index, (what, attributes, inside, spans) in enumerate(CASES):
    page.append('<clipPath id="c%d" %s>%s</clipPath>' % (index, attributes, inside))
page.append('</defs></svg><svg class="none"><clipPath id="gone">%s</clipPath></svg>' % FIRST)
for index in range(len(CASES)):
    page.append('<div class="box" style="top:%dpx;clip-path:url(#c%d)"></div>' % (index * 50, index))
page.append('<div class="box" style="top:%dpx;clip-path:url(#gone)"></div>' % (len(CASES) * 50))
page.append('<script>setTimeout(function(){document.getElementById("later").setAttribute("class","none")},200)</script>')
with open(os.path.join(work, "page.html"), "w") as out:
    out.write("".join(page))

height = (len(CASES) + 1) * 50
picture = os.path.join(work, "page.ppm")
subprocess.run([browser, "--render", "--settle-ms=600", "--width=100", "--height=%d" % height, "--output=" + picture,
                os.path.join(work, "page.html")], check=True, timeout=60, stdout=subprocess.DEVNULL)
with open(picture, "rb") as data:
    assert data.readline().strip() == b"P6"
    width, height = map(int, data.readline().split())
    data.readline()
    pixels = data.read()

def spans_of(row):
    found, start = [], None
    for x in range(width + 1):
        green = x < width and pixels[3 * (row * width + x)] < 128
        if green and start is None:
            start = x
        elif not green and start is not None:
            found.append((start, x))
            start = None
    return found

failures = 0
for index, (what, attributes, inside, spans) in enumerate(CASES + [("a clipPath in an svg under display: none", "", "", [(0, 80)])]):
    got = spans_of(index * 50 + 20)
    print("%s: %s (%s, expected %s)" % ("ok" if got == spans else "FAIL", what, got, spans))
    failures += got != spans
print("%s: %s" % (name, "PASS" if failures == 0 else "FAIL (%d)" % failures))
sys.exit(failures != 0)
PY
