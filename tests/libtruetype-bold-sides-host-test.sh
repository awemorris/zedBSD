#!/bin/sh
# Builds and runs tests/libtruetype-bold-sides-host-test.c (libtruetype, unchanged) under ASan and UBSan, from the
# top of the tree: bold glyphs whose contours do not all turn the same way.  Last line: PASS or FAIL.
#   sh tests/libtruetype-bold-sides-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/bold-sides}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype

# The font: pairs of glyphs that fill the same places, the first of each with every contour turning as it should.
${PYTHON:-/usr/bin/python3} -I - "$out/sides.ttf" <<'PY' || { echo "FAIL (font)"; exit 1; }
import sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

def glyph(*boxes):
    pen = TTGlyphPen(None)
    for left, bottom, right, top, clockwise in boxes:
        corners = [(left, bottom), (left, top), (right, top), (right, bottom)]
        if not clockwise:
            corners.reverse()
        pen.moveTo(corners[0])
        for corner in corners[1:]:
            pen.lineTo(corner)
        pen.closePath()
    return pen.glyph()

ring = [(0, 0, 1000, 1000, True), (100, 100, 900, 900, False)]
glyphs = {
    "inside": glyph(*ring, (400, 400, 600, 600, True)),
    "inside-odd": glyph(*ring, (400, 400, 600, 600, False)),
    "beside": glyph((0, 0, 600, 800, True), (800, 0, 900, 800, True)),
    "beside-odd": glyph((0, 0, 600, 800, True), (800, 0, 900, 800, False)),
    "even": glyph((0, 0, 300, 800, True), (600, 0, 900, 800, True)),
    "even-odd": glyph((0, 0, 300, 800, True), (600, 0, 900, 800, False)),
    "whole": glyph((0, 0, 900, 800, True)),
    "overlap": glyph((0, 0, 600, 800, True), (300, 0, 900, 800, True)),
}
order = [".notdef"] + list(glyphs)
glyphs[".notdef"] = TTGlyphPen(None).glyph()
builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder(order)
builder.setupCharacterMap({97 + index: name for index, name in enumerate(order[1:])})
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics({name: (1000, 0) for name in order})
builder.setupHorizontalHeader(ascent=1000, descent=0)
builder.setupNameTable({"familyName": "Sides", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
builder.save(sys.argv[1])
PY

${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/face.c $d/cmap.c $d/outline.c $d/render.c $d/glyph.c $d/design.c \
    $d/contour.c $d/color.c $d/companion.c $d/cff.c $d/variation.c \
    tests/libtruetype-bold-sides-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/sides.ttf"; then
	echo PASS
else
	echo FAIL
	exit 1
fi
