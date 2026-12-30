#!/bin/sh
# Checks the kerning of text: the pairs of a font's GPOS table (listed, by classes, in an extension lookup, of two
# lookups) and of its older table; font-kerning, font-feature-settings and the canvas's fontKerning; a space's pair;
# the lines, the places of the characters and an SVG text; and, under ASan, damaged fonts.
# Last line: browser-kerning-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-kerning-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-kerning}
name=browser-kerning-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/inc" || exit 1

# Fonts whose every glyph is half an em wide: with the pairs in GPOS, in the older table, and in both.
${PYTHON:-/usr/bin/python3} -I - "$work" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import sys
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import newTable
from fontTools.ttLib.tables._k_e_r_n import KernTable_format_0

NAMES = [".notdef", "space", "A", "V", "T", "o", "W", "f_i", "f", "i"]
FEATURE = """
languagesystem DFLT dflt;
languagesystem latn dflt;
@T = [T W];
@o = [o i];
feature liga { sub f i by f_i; } liga;
lookup PAIRS { pos A V -100; pos V A -80; pos space T -40; pos o space 20; pos f_i V -60; } PAIRS;
lookup CLASSES useExtension { pos @T @o -120; } CLASSES;
lookup MORE { pos A V <0 0 -10 0>; } MORE;
feature kern { lookup PAIRS; lookup CLASSES; lookup MORE; } kern;
"""

def make(path, positions, old):
    builder = FontBuilder(1000, isTTF=True)
    builder.setupGlyphOrder(NAMES)
    builder.setupCharacterMap({32: "space", 65: "A", 86: "V", 84: "T", 111: "o", 87: "W", 102: "f", 105: "i"})
    glyphs = {}
    for name in NAMES:
        pen = TTGlyphPen(None)
        if name != "space":
            pen.moveTo((50, 0)); pen.lineTo((50, 700)); pen.lineTo((450, 700)); pen.lineTo((450, 0)); pen.closePath()
        glyphs[name] = pen.glyph()
    builder.setupGlyf(glyphs)
    builder.setupHorizontalMetrics({name: (500, 50) for name in NAMES})
    builder.setupHorizontalHeader(ascent=800, descent=-200)
    builder.setupNameTable({"familyName": "Pairs", "styleName": "Regular"})
    builder.setupOS2()
    builder.setupPost()
    if positions:
        addOpenTypeFeaturesFromString(builder.font, FEATURE)
    if old:
        table = newTable("kern")
        table.version = 0
        pairs = KernTable_format_0()
        pairs.version, pairs.coverage, pairs.tupleIndex, pairs.apple = 0, 1, None, False
        pairs.kernTable = {("A", "V"): -200, ("T", "o"): 50}
        table.kernTables = [pairs]
        builder.font["kern"] = table
    builder.save(path)

make(sys.argv[1] + "/new.ttf", True, False)
make(sys.argv[1] + "/old.ttf", False, True)
make(sys.argv[1] + "/both.ttf", True, True)
PY

cat > "$work/page.html" <<'HTML'
<!doctype html><meta charset=utf-8>
<style>
@font-face { font-family: New; src: url(new.ttf); }
@font-face { font-family: Old; src: url(old.ttf); }
@font-face { font-family: Both; src: url(both.ttf); }
body { margin: 0; font: 100px New; }
span { white-space: pre; }
</style>
<div><span id=plain>oo</span></div>
<div><span id=pair>AVA</span></div>
<div><span id=classes>ToWi</span></div>
<div><span id=space>o T</span></div>
<div><span id=ligature>fiV</span></div>
<div><span id=spaced style="letter-spacing: 10px">AV</span></div>
<div><span id=off style="font-kerning: none">AVA</span></div>
<div><span id=normal style="font-kerning: normal">AVA</span></div>
<div><span id=feature style="font-feature-settings: 'kern' 0">AVA</span></div>
<div><span id=forced style="font-kerning: none; font-feature-settings: 'kern'">AVA</span></div>
<div><span id=inherited style="font-kerning: none"><b style="font-weight: 400">AVA</b></span></div>
<div><span id=old style="font-family: Old">AVTo</span></div>
<div><span id=both style="font-family: Both">AVTo</span></div>
<div><span id=small style="font-size: 10px">AVA</span></div>
<div id=wraps style="width: 172px"><span id=line style="white-space: normal">AVAV To</span></div>
<svg width=400 height=120><text id=drawn y=100 font-size=100>AVA</text></svg>
<script>
function round(number) { return Math.round(number * 10) / 10; }
function width(id) { return round(document.getElementById(id).getBoundingClientRect().width); }
document.fonts.ready.then(function () { setTimeout(function () {
	var said = [], range = document.createRange(), text = pair.firstChild, places = [], context, index;
	['plain', 'pair', 'classes', 'space', 'ligature', 'spaced', 'off', 'normal', 'feature', 'forced', 'inherited', 'old', 'both', 'small'].forEach(function (id) {
		said.push(id + ' ' + width(id));
	});
	console.log('AT widths ' + said.join(', '));
	for (index = 0; index < 3; index++) {
		range.setStart(text, index);
		range.setEnd(text, index + 1);
		places.push(round(range.getBoundingClientRect().left) + '+' + round(range.getBoundingClientRect().width));
	}
	console.log('AT places ' + places.join(' '));
	console.log('AT lines ' + line.getClientRects().length + ' ' + round(line.getClientRects()[0].width));
	console.log('AT computed ' + [off, normal, pair, inherited.firstChild].map(function (one) { return getComputedStyle(one).fontKerning; }).join(' '));
	console.log('AT svg ' + round(drawn.getComputedTextLength()) + ' ' + round(drawn.getStartPositionOfChar(2).x));
	context = document.createElement('canvas').getContext('2d');
	context.font = '100px New';
	places = [context.fontKerning + ' ' + round(context.measureText('AVA').width)];
	['none', 'NORMAL', 'normal'].forEach(function (word) {
		context.fontKerning = word;
		places.push(context.fontKerning + ' ' + round(context.measureText('AVA').width));
	});
	console.log('AT canvas ' + places.join(', '));
}, 100); });
</script>
HTML
timeout 60 "$browser" --run --settle-ms=600 --width=800 --height=600 "$work/page.html" 2>&1 | sed -n 's/.*AT /AT /p' > "$work/said"
cat > "$work/wanted" <<'WANTED'
AT widths plain 100, pair 131, classes 176, space 148, ligature 94, spaced 109, off 150, normal 131, feature 150, forced 131, inherited 150, old 185, both 177, small 13.1
AT places 0+39 39+42 81+50
AT lines 2 170
AT computed none normal auto none
AT svg 131 81
AT canvas auto 131, none 150, none 150, normal 131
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
	timeout 120 "$work/bounds" "$work/new.ttf" "$work/old.ttf" "$work/both.ttf" || failed=1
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
