#!/bin/sh
# Checks the natural width of a field and a textarea by the measures of their
# font: the average width of a font of letters, and the width of the digit
# zero (half an em without one) for a font whose average is that of full-width
# characters; and that a textarea has room for a scroll bar unless its lines
# never scroll.
# Last line: browser-control-wide-font-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-wide-font-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-wide-font}
name=browser-control-wide-font-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Fonts by the average width they say and the width of their zero (none: 0).
${PYTHON:-/usr/bin/python3} -I - "$work" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

for average, zero in ((500, 500), (840, 500), (860, 500), (979, 555), (1000, 600), (979, 0)):
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder([".notdef", "kana", "zero"])
    builder.setupCharacterMap({0x3042: "kana", 0x30: "zero"} if zero else {0x3042: "kana"})
    pen = TTGlyphPen(None)
    pen.moveTo((100, 0)); pen.lineTo((100, 700)); pen.lineTo((900, 700)); pen.lineTo((900, 0)); pen.closePath()
    glyph = pen.glyph()
    builder.setupGlyf({one: glyph for one in (".notdef", "kana", "zero")})
    builder.setupHorizontalMetrics({".notdef": (1000, 100), "kana": (1000, 100), "zero": (zero or 700, 100)})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Wide", "styleName": "Regular"})
    builder.setupOS2(xAvgCharWidth=average)
    builder.setupPost()
    builder.font["OS/2"].recalcAvgCharWidth = lambda font: average
    builder.save("%s/f%d_%d.ttf" % (sys.argv[1], average, zero))
PY

cat > "$work/page.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<style>input, textarea { font-size: 20px; border: 0; padding: 0; }</style>
<script>
['500_500', '840_500', '860_500', '979_555', '1000_600', '979_0'].forEach(function (name) {
	document.fonts.add(new FontFace('f' + name, 'url(f' + name + '.ttf)'));
	document.write('<input id=i' + name + ' style="font-family: f' + name + '"><textarea id=t' + name + ' cols=20 style="font-family: f' + name + '; overflow: ' + (name === '500_500' ? 'auto' : 'hidden') + '"></textarea><br>');
});
Promise.all(Array.from(document.fonts).map(function (font) { return font.load(); })).then(function () { setTimeout(function () {
	document.querySelectorAll('input').forEach(function (field) {
		console.log('AT ' + field.id + ' ' + Math.round(field.getBoundingClientRect().width) + ' ' + Math.round(field.nextSibling.getBoundingClientRect().width));
	});
}, 100); });
</script>
HTML
timeout 60 "$browser" --run --settle-ms=600 --width=800 --height=600 "$work/page.html" 2>&1 | sed -n 's/.*AT /AT /p' > "$work/said"
cat > "$work/wanted" <<'WANTED'
AT i500_500 206 215
AT i840_500 340 340
AT i860_500 200 200
AT i979_555 222 222
AT i1000_600 400 400
AT i979_0 200 200
WANTED
if diff "$work/wanted" "$work/said"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
