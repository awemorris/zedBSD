#!/bin/sh
# Checks the proportional alternates of full-width glyphs (the font feature
# palt): the widths, the places of the characters and of the ink drawn, a
# field, an SVG text, that only text that asks for them has them, that they
# add to the kerning, and that a vertical line keeps the full widths; and,
# under ASan, damaged fonts.
# Last line: browser-palt-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-palt-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-palt}
name=browser-palt-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/inc" || exit 1

# A font of glyphs an em wide: a bracket with its ink at the right, a stop at the left, a letter in the middle.
${PYTHON:-/usr/bin/python3} -I - "$work/wide.ttf" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import sys
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

INK = {".notdef": (100, 900), "open": (600, 900), "stop": (100, 400), "kana": (200, 800), "zero": (100, 400)}
builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder(list(INK))
builder.setupCharacterMap({0x300c: "open", 0x3002: "stop", 0x3042: "kana", 0x30: "zero"})
glyphs = {}
for name, (left, right) in INK.items():
    pen = TTGlyphPen(None)
    pen.moveTo((left, 0)); pen.lineTo((left, 700)); pen.lineTo((right, 700)); pen.lineTo((right, 0)); pen.closePath()
    glyphs[name] = pen.glyph()
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics({name: (1000 if name != "zero" else 500, INK[name][0]) for name in INK})
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Wide", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
addOpenTypeFeaturesFromString(builder.font, """
languagesystem DFLT dflt;
languagesystem latn dflt;
lookup ENDS { pos open <-500 0 -500 0>; pos stop <0 0 -500 0>; } ENDS;
lookup KANA useExtension { pos kana <-100 0 -200 0>; } KANA;
feature palt { lookup ENDS; lookup KANA; } palt;
feature kern { pos kana stop -50; } kern;
""")
builder.save(sys.argv[1])
PY

cat > "$work/page.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<style>
@font-face { font-family: Wide; src: url(wide.ttf); }
body { margin: 0; font: 100px/100px Wide; }
div { height: 100px; }
.palt { font-feature-settings: "palt"; }
input { font: inherit; font-feature-settings: inherit; border: 0; padding: 0; margin: 0; width: 700px; height: 100px; display: block; }
</style>
<div class=palt><span id=palt>「あ。</span></div>
<div><span id=plain>「あ。</span></div>
<div class=palt><input id=field value="「あ。"></div>
<svg width=700 height=100 style="display: block" class=palt><text id=drawn y=80>「あ。</text></svg>
<div class=palt><span id=off style="font-feature-settings: 'palt' 0">「あ。</span></div>
<div class=palt><span id=alone style="font-feature-settings: 'palt' 1, 'kern' 0">「あ。</span></div>
<div class=palt style="writing-mode: vertical-rl; height: 400px"><span id=tall>「「「</span></div>
<script>
document.fonts.ready.then(function () { setTimeout(function () {
	var range = document.createRange(), text = palt.firstChild, places = [], index;
	console.log('AT widths ' + ['palt', 'plain', 'off', 'alone'].map(function (id) { return id + ' ' + Math.round(document.getElementById(id).getBoundingClientRect().width); }).join(', '));
	for (index = 0; index < 3; index++) {
		range.setStart(text, index);
		range.setEnd(text, index + 1);
		places.push(Math.round(range.getBoundingClientRect().left) + '+' + Math.round(range.getBoundingClientRect().width));
	}
	console.log('AT places ' + places.join(' '));
	console.log('AT svg ' + Math.round(drawn.getComputedTextLength()) + ' tall ' + Math.round(tall.getBoundingClientRect().height));
}, 100); });
</script>
HTML
timeout 60 "$browser" --run --settle-ms=600 --width=800 --height=600 --output="$work/page.ppm" "$work/page.html" 2>&1 | sed -n 's/.*AT /AT /p' > "$work/said"

# Where the ink is across the first four lines, in runs of dark pixels.
${PYTHON:-/usr/bin/python3} -I - "$work/page.ppm" >> "$work/said" <<'PY'
import sys

data = open(sys.argv[1], "rb").read()
magic, width, height, most, pixels = data.split(None, 4)
width = int(width)
pixels = data[-width * int(height) * 3:]
for line, name in enumerate(["palt", "plain", "field", "svg"]):
    y = line * 100 + 50
    row = [pixels[(y * width + x) * 3] < 128 for x in range(700)] + [False]
    runs = []
    for x, dark in enumerate(row):
        if dark and (x == 0 or not row[x - 1]):
            start = x
        if not dark and x > 0 and row[x - 1]:
            runs.append("%d-%d" % (start, x))
    print("AT ink", name, " ".join(runs))
PY
cat > "$work/wanted" <<'WANTED'
AT widths palt 175, plain 295, off 295, alone 180
AT places 0+50 50+75 125+50
AT svg 175 tall 300
AT ink palt 10-40 60-120 135-165
AT ink plain 60-90 120-180 205-235
AT ink field 10-40 60-120 135-165
AT ink svg 10-40 60-120 135-165
WANTED
failed=0
if ! diff "$work/wanted" "$work/said"; then
	failed=1
fi

# Damaged fonts, read under ASan and UBSan.
ln -sfn "$root/include/libc/truetype" "$work/inc/truetype"
ln -sfn "$root/include/libc/browser" "$work/inc/browser"
d=userland/desktop
if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$work/inc" -I. -I$d/libbrowser -I$d/libtruetype \
    $d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c $d/libtruetype/render.c \
    $d/libtruetype/glyph.c $d/libtruetype/design.c $d/libtruetype/contour.c $d/libtruetype/color.c \
    $d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/variation.c \
    $d/libbrowser/text/kern.c $d/libbrowser/text/ligature.c $d/libbrowser/base/buffer.c $d/libbrowser/base/utf.c \
    $d/libbrowser/base/once.c $d/libbrowser/base/thread.c \
    tests/browser-kerning-bounds-host-test.c -lm -lpthread -o "$work/bounds"; then
	timeout 120 "$work/bounds" "$work/wide.ttf" || failed=1
else
	echo "FAIL (bounds build)"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
