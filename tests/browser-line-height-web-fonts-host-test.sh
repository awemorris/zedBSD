#!/bin/sh
# Checks that a line of line-height: normal is as tall as each web font of the
# font-family list its text draws from needs, only on the lines that use it,
# and that a given line height is kept.
# Last line: browser-line-height-web-fonts-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-line-height-web-fonts-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-line-height-web-fonts}
name=browser-line-height-web-fonts-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Two fonts of one letter each: "low" reaches 0.8 em up and 0.2 em down, "tall" 1.5 em up and 0.5 em down.
/usr/bin/python3 -I - "$work/page.html" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import base64, io, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

def font(family, letter, ascent, descent):
    pen = TTGlyphPen(None)
    pen.moveTo((100, 0)); pen.lineTo((100, 700)); pen.lineTo((900, 700)); pen.lineTo((900, 0)); pen.closePath()
    glyph = pen.glyph()
    build = FontBuilder(1000, isTTF=True)
    build.setupGlyphOrder(['.notdef', letter])
    build.setupCharacterMap({ord(letter): letter})
    build.setupGlyf({'.notdef': glyph, letter: glyph})
    build.setupHorizontalMetrics({'.notdef': (1000, 100), letter: (1000, 100)})
    build.setupHorizontalHeader(ascent=ascent, descent=-descent)
    build.setupNameTable({'familyName': family, 'styleName': 'Regular'})
    build.setupOS2(sTypoAscender=ascent, sTypoDescender=-descent, sTypoLineGap=0, usWinAscent=ascent, usWinDescent=descent)
    build.setupPost()
    out = io.BytesIO()
    build.save(out)
    return 'url(data:font/ttf;base64,%s)' % base64.b64encode(out.getvalue()).decode()

PAGE = '''<!DOCTYPE html><style>@font-face{font-family:low;src:%s}@font-face{font-family:tall;src:%s}
div{font:20px/normal low,tall;width:100px}</style>
<div id="a">A</div><div id="b">AB</div><div id="c">B</div><div id="d">AB AAAA AAAA</div><div id="e" style="line-height:24px">AB</div>
<script>document.fonts.ready.then(function () { setTimeout(function () {
  console.log('RES ' + [a, b, c, d, e].map(function (e) { return e.offsetHeight; }));
}, 200); });</script>'''
open(sys.argv[1], 'w').write(PAGE % (font('low', 'A', 800, 200), font('tall', 'B', 1500, 500)))
PY

timeout 60 "$browser" --run --settle-ms=3000 "$work/page.html" > "$work/out.txt" 2>&1
got=$(grep '^RES ' "$work/out.txt")
want='RES 20,40,40,80,24'
if [ "$got" = "$want" ]; then
	echo "$name: PASS"
	exit 0
fi
echo "got: $got"
echo "want: $want"
echo "$name: FAIL"
exit 1
