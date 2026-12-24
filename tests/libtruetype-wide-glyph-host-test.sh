#!/bin/sh
# Builds and runs tests/libtruetype-wide-glyph-host-test.c (libtruetype, unchanged) under ASan and UBSan, from the
# top of the tree: glyphs wider than 1024 pixels, up to the widest box it draws.  Last line: PASS or FAIL.
#   sh tests/libtruetype-wide-glyph-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/wide-glyph}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype

# The font: an em of 1024 units, and three rectangles wider than it.
${PYTHON:-/usr/bin/python3} -I - "$out/wide.ttf" <<'PY' || { echo "FAIL (font)"; exit 1; }
import sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

def rectangle(width):
    pen = TTGlyphPen(None)
    pen.moveTo((0, 0))
    pen.lineTo((0, 1024))
    pen.lineTo((width, 1024))
    pen.lineTo((width, 0))
    pen.closePath()
    return pen.glyph()

widths = {"wide": 5120, "widest": 2048, "over": 2049}
order = [".notdef"] + list(widths)
glyphs = {name: rectangle(width) for name, width in widths.items()}
glyphs[".notdef"] = TTGlyphPen(None).glyph()
builder = FontBuilder(1024, isTTF=True)
builder.setupGlyphOrder(order)
builder.setupCharacterMap({97: "wide", 98: "widest", 99: "over"})
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics({name: (widths.get(name, 1024), 0) for name in order})
builder.setupHorizontalHeader(ascent=1024, descent=0)
builder.setupNameTable({"familyName": "Wide", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
builder.save(sys.argv[1])
PY

${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/face.c $d/cmap.c $d/outline.c $d/render.c $d/glyph.c $d/design.c \
    $d/contour.c $d/color.c $d/companion.c $d/cff.c $d/variation.c \
    tests/libtruetype-wide-glyph-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/wide.ttf"; then
	echo PASS
else
	echo FAIL
	exit 1
fi
