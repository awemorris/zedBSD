#!/bin/sh
# Checks that a nonzero letter-spacing turns off a font's optional ligatures ('liga') and keeps its required ones
# ('rlig', 'rclt'), in text and in a button's label, and that letter-spacing 0 and normal keep every ligature.
# The font is made here: the letters are half an em wide, a ligature three tenths.
# Last line: browser-letter-spacing-ligatures-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-letter-spacing-ligatures-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-letter-spacing-ligatures-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-letter-spacing-ligatures.XXXXXX") || exit 1
fi

/usr/bin/python3 -I - "$work" <<'PY' || { echo "browser-letter-spacing-ligatures-host-test: FAIL (font)"; exit 1; }
import base64, io, sys
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

letters = "abcdefghij"
ligatures = ["a_b", "c_d", "e_f", "i_j"]
names = [".notdef", "space"] + list(letters) + ligatures
builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder(names)
mapping = {ord(c): c for c in letters}
mapping[32] = "space"
builder.setupCharacterMap(mapping)
glyphs, widths = {}, {}
for name in names:
    pen = TTGlyphPen(None)
    if name not in (".notdef", "space"):
        pen.moveTo((20, 0))
        pen.lineTo((20, 700))
        pen.lineTo((200, 700))
        pen.lineTo((200, 0))
        pen.closePath()
    glyphs[name] = pen.glyph()
    widths[name] = (300 if name in ligatures else 500, 20 if name not in (".notdef", "space") else 0)
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics(widths)
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Ligs", "styleName": "Regular"})
builder.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200)
builder.setupPost()
addOpenTypeFeaturesFromString(builder.font, """
languagesystem DFLT dflt;
languagesystem latn dflt;
feature liga { sub a b by a_b; sub c d by c_d; } liga;
feature rclt { sub e f by e_f; } rclt;
feature rlig { sub i j by i_j; } rlig;
""")
buffer = io.BytesIO()
builder.save(buffer)
url = "data:font/ttf;base64," + base64.b64encode(buffer.getvalue()).decode()
rows = []
for text in ("ab", "cd", "ef", "ij"):
    for spacing in ("normal", "0px", "10px"):
        rows.append((text, spacing))
with open(sys.argv[1] + "/page.html", "w") as out:
    out.write('<!DOCTYPE html><meta charset="utf-8"><style>@font-face{font-family:L;src:url(%s)}'
              'body{margin:0;font:100px/120px L}button{font:inherit;border:0;padding:0;margin:0;display:block}'
              'span{white-space:pre}</style>' % url)
    for text, spacing in rows:
        out.write('<div><span id="s-%s-%s" style="letter-spacing:%s">%s</span></div>' % (text, spacing, spacing, text))
    for text in ("ab", "ij"):
        for spacing in ("0px", "10px"):
            out.write('<button id="b-%s-%s" style="letter-spacing:%s">%s</button>' % (text, spacing, spacing, text))
    out.write('<div style="width:200px;letter-spacing:10px"><span id="wrap" style="white-space:normal">ab ab</span></div>')
    out.write('<script>document.fonts.ready.then(function () { setTimeout(function () {'
              'for (const e of document.querySelectorAll("span,button"))'
              ' console.log("W " + e.id + " " + Math.round(e.getBoundingClientRect().width));'
              'console.log("H wrap " + document.getElementById("wrap").getClientRects().length);'
              '}, 100); });</script>')
PY

timeout 60 "$browser" --run --settle-ms=800 --width=600 --height=2000 "$work/page.html" > "$work/out" 2>&1
grep -o '[WH] .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
W s-ab-normal 30
W s-ab-0px 30
W s-ab-10px 120
W s-cd-normal 30
W s-cd-0px 30
W s-cd-10px 120
W s-ef-normal 30
W s-ef-0px 30
W s-ef-10px 40
W s-ij-normal 30
W s-ij-0px 30
W s-ij-10px 40
W b-ab-0px 30
W b-ab-10px 120
W b-ij-0px 30
W b-ij-10px 40
W wrap 120
H wrap 2
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-letter-spacing-ligatures-host-test: PASS"
	exit 0
fi
echo "browser-letter-spacing-ligatures-host-test: FAIL"
exit 1
