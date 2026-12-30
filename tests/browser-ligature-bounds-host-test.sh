#!/bin/sh
# Builds and runs tests/browser-ligature-bounds-host-test.c (libbrowser's ligature.c and libtruetype, unchanged)
# under ASan and UBSan, from the top of the tree: a GSUB feature list that names more features than it holds is read
# no further than the file.  Last line: PASS or FAIL.
#   sh tests/browser-ligature-bounds-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/ligature-bounds}
mkdir -p "$out/inc"
for name in truetype browser; do
	ln -sfn "$PWD/include/libc/$name" "$out/inc/$name"
done
d=userland/desktop

${PYTHON:-/usr/bin/python3} -I - "$out/short.ttf" <<'PY' || { echo "FAIL (font)"; exit 1; }
import io, struct, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder([".notdef", "a"])
builder.setupCharacterMap({97: "a"})
builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "a": TTGlyphPen(None).glyph()})
builder.setupHorizontalMetrics({".notdef": (500, 0), "a": (500, 0)})
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Short", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
buffer = io.BytesIO()
builder.save(buffer)
buffer.seek(0)
reader = TTFont(buffer).reader
tables = {tag: reader[tag] for tag in reader.keys()}

# Version 1.0, empty script and lookup lists, and last in the table a feature list that names far more records
# than the one 'vert' record and its empty feature it holds.
tables["GSUB"] = struct.pack(">HHHHH", 1, 0, 10, 14, 12) + struct.pack(">HH", 0, 0) + \
    struct.pack(">H4sHHH", 0xFFFF, b"vert", 8, 0, 0)

tags = sorted(tables)
place = 12 + 16 * len(tags)
places, body = {}, b""
for tag in [t for t in tags if t != "GSUB"] + ["GSUB"]:
    places[tag] = place + len(body)
    body += tables[tag]
    if tag != "GSUB":
        body += b"\0" * (-len(tables[tag]) % 4)
head = struct.pack(">IHHHH", 0x00010000, len(tags), 0, 0, 0)
for tag in tags:
    head += struct.pack(">4sIII", tag.encode(), 0, places[tag], len(tables[tag]))
open(sys.argv[1], "wb").write(head + body)
PY

${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d/libbrowser -I$d/libtruetype \
    $d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c $d/libtruetype/render.c \
    $d/libtruetype/glyph.c $d/libtruetype/design.c $d/libtruetype/contour.c $d/libtruetype/color.c \
    $d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/variation.c \
    $d/libbrowser/text/ligature.c $d/libbrowser/text/kern.c $d/libbrowser/base/buffer.c $d/libbrowser/base/utf.c \
    $d/libbrowser/base/once.c $d/libbrowser/base/thread.c \
    tests/browser-ligature-bounds-host-test.c -lm -lpthread -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/short.ttf"; then
	echo PASS
else
	echo FAIL
	exit 1
fi
