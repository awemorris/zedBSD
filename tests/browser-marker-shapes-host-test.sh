#!/bin/sh
# Checks the shapes list markers are drawn as, the bullets and the triangles of
# a details' summary: how large they are for the font, where they are outside
# and inside the item, and the room before the content.
# Last line: browser-marker-shapes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-marker-shapes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-marker-shapes}
name=browser-marker-shapes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A font that is 0.8 em tall over the baseline and 0.2 em under it, whose letter has no ink.
${PYTHON:-/usr/bin/python3} -I - "$work/box.ttf" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

NAMES = [".notdef", "space", "A"]
builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder(NAMES)
builder.setupCharacterMap({32: "space", 65: "A"})
glyphs = {}
for name in NAMES:
    pen = TTGlyphPen(None)
    glyphs[name] = pen.glyph()
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics({name: (1000, 0) for name in NAMES})
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Box", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
builder.save(sys.argv[1])
PY

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>@font-face{font-family:Box;src:url(box.ttf)}body{margin:0;font:20px/20px Box}
ul,details{position:absolute;margin:0;padding:0;left:50px;width:100px}ul[dir=rtl]{left:0;width:50px}i{display:inline-block;width:1px}</style>
<ul style="top:0"><li>A</ul>
<ul style="top:40px;list-style:square"><li>A</ul>
<ul style="top:80px;list-style:square inside"><li><i></i></ul>
<ul style="top:120px;list-style:disclosure-closed"><li>A</ul>
<details style="top:160px"><summary><i></i></summary></details>
<details style="top:200px" open><summary>A</summary></details>
<ul style="top:240px;list-style:square" dir="rtl"><li>A</ul>
<ul style="top:280px;list-style:square;font-size:40px;line-height:40px"><li>A</ul>
<ul style="top:340px;list-style:circle"><li>A</ul>
<ul style="top:380px;list-style:square"><li><div style="padding-top:4px">A</div></ul>
<script>
document.fonts.load("20px Box", "A").then(() => {
  const places = [...document.querySelectorAll("i")].map((e) => Math.round(e.getBoundingClientRect().left - 50));
  console.log("PLACES " + places.join(" "));
});
</script>
HTML

# The dark pixels of each row of the page against the wanted rectangles (left, top, right, bottom) and areas.
timeout 30 "$browser" --run --settle-ms=500 --width=200 --height=420 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
grep -q "PLACES 26 21" "$work/log" || { grep PLACES "$work/log"; echo "$name: FAIL (places)"; exit 1; }
if ${PYTHON:-/usr/bin/python3} -I - "$work/out.ppm" <<'PY'
import re, sys

data = open(sys.argv[1], 'rb').read()
head = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255\s', data)
width, pixels = int(head[1]), data[head.end():]
WANT = [
    ('disc', 0, (33, 9, 38, 14), 20), ('square', 40, (33, 9, 38, 14), 25), ('square inside', 80, (50, 9, 55, 14), 25),
    ('closed', 120, (28, 2, 41, 16), 75.4), ('closed summary', 160, (50, 2, 62, 16), 75.4), ('open summary', 200, (50, 3, 64, 15), 75.4),
    ('square rtl', 240, (62, 9, 67, 14), 25), ('square 40', 280, (22, 16, 33, 27), 121), ('circle', 340, (32, 8, 39, 15), 16),
    ('square of a block', 380, (33, 13, 38, 18), 25),
]
failed = 0
for name, top, want, area in WANT:
    xs, ys, total = [], [], 0.0
    for y in range(top, top + 40):
        for x in range(width):
            dark = 255 - pixels[(y * width + x) * 3]
            if dark > 8:
                xs.append(x)
                ys.append(y - top)
                total += dark / 255
    got = (min(xs), min(ys), max(xs) + 1, max(ys) + 1) if xs else None
    if got is None or any(abs(a - b) > 1 for a, b in zip(got, want)) or abs(total - area) > 5:
        print('WRONG', name, got, round(total, 1))
        failed = 1
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
