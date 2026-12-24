#!/bin/sh
# Builds and runs tests/libtruetype-bounds-host-test.c (libtruetype, unchanged) under ASan and UBSan, from the top
# of the tree: a simple glyph of no contours, and a colour bitmap index too short for its list.
# Last line: PASS or FAIL.
#   sh tests/libtruetype-bounds-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/bounds}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype

${PYTHON:-/usr/bin/python3} -I - "$out" <<'PY' || { echo "FAIL (fonts)"; exit 1; }
import io, os, struct, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

out = sys.argv[1]

pen = TTGlyphPen(None)
pen.moveTo((0, 0))
pen.lineTo((0, 700))
pen.lineTo((500, 700))
pen.lineTo((500, 0))
pen.closePath()
builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder([".notdef", "a"])
builder.setupCharacterMap({97: "a"})
builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "a": pen.glyph()})
builder.setupHorizontalMetrics({".notdef": (500, 0), "a": (500, 0)})
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Bounds", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
buffer = io.BytesIO()
builder.save(buffer)
buffer.seek(0)
reader = TTFont(buffer).reader
tables = {tag: reader[tag] for tag in reader.keys()}

def sfnt(tables, last):
    """A font file with the named table at its very end."""
    tags = sorted(tables)
    place = 12 + 16 * len(tags)
    places, body = {}, b""
    for tag in [t for t in tags if t != last] + [last]:
        places[tag] = place + len(body)
        body += tables[tag]
        if tag != last:
            body += b"\0" * (-len(tables[tag]) % 4)
    head = struct.pack(">IHHHH", 0x00010000, len(tags), 0, 0, 0)
    for tag in tags:
        head += struct.pack(">4sIII", tag.encode(), 0, places[tag], len(tables[tag]))
    return head + body

# 1. Glyph 1's count of contours becomes zero; the entry stays as long as it was.
long_loca = struct.unpack_from(">h", tables["head"], 50)[0]
if long_loca:
    start, end = struct.unpack_from(">II", tables["loca"], 4)
else:
    start, end = (2 * v for v in struct.unpack_from(">HH", tables["loca"], 2))
assert end - start >= 12
glyf = bytearray(tables["glyf"])
struct.pack_into(">h", glyf, start, 0)
changed = dict(tables, glyf=bytes(glyf))
open(os.path.join(out, "contours.ttf"), "wb").write(sfnt(changed, "glyf"))

# 2. A colour bitmap index whose format 4 subtable ends after its count of glyphs: one strike for glyph 1, its
# array of subtables at 56, the subtable 8 bytes into it, and nothing after the count.
record = struct.pack(">IIII", 56, 20, 1, 0) + bytes(24) + struct.pack(">HHBBBB", 1, 1, 16, 16, 32, 1)
cblc = struct.pack(">II", 0x00030000, 1) + record + struct.pack(">HHI", 1, 1, 8) + struct.pack(">HHII", 4, 17, 4, 0x10000000)
changed = dict(tables, CBLC=cblc, CBDT=struct.pack(">I", 0x00030000))
open(os.path.join(out, "color.ttf"), "wb").write(sfnt(changed, "CBLC"))
PY

${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/face.c $d/cmap.c $d/outline.c $d/render.c $d/glyph.c $d/design.c \
    $d/contour.c $d/color.c $d/companion.c \
    tests/libtruetype-bounds-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
failed=0
timeout 60 "$out/test" contours "$out/contours.ttf" || failed=1
timeout 60 "$out/test" color "$out/color.ttf" || failed=1
if [ $failed -eq 0 ]; then
	echo PASS
else
	echo FAIL
	exit 1
fi
