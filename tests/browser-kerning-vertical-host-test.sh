#!/bin/sh
# Checks the kerning of vertical text: the pairs of characters that stand
# upright are not kerned, those of the turned characters are.
# Last line: browser-kerning-vertical-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-kerning-vertical-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-kerning-vertical}
name=browser-kerning-vertical-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A font whose every glyph is an em wide, with one pair of letters and one of kana.
${PYTHON:-/usr/bin/python3} -I - "$work/pairs.ttf" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import sys
from fontTools.feaLib.builder import addOpenTypeFeaturesFromString
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen

NAMES = [".notdef", "A", "V", "a_kana", "i_kana"]
builder = FontBuilder(1000, isTTF=True)
builder.setupGlyphOrder(NAMES)
builder.setupCharacterMap({65: "A", 86: "V", 0x3042: "a_kana", 0x3044: "i_kana"})
glyphs = {}
for name in NAMES:
    pen = TTGlyphPen(None)
    pen.moveTo((50, 0)); pen.lineTo((50, 700)); pen.lineTo((900, 700)); pen.lineTo((900, 0)); pen.closePath()
    glyphs[name] = pen.glyph()
builder.setupGlyf(glyphs)
builder.setupHorizontalMetrics({name: (1000, 50) for name in NAMES})
builder.setupHorizontalHeader(ascent=800, descent=-200)
builder.setupNameTable({"familyName": "Pairs", "styleName": "Regular"})
builder.setupOS2()
builder.setupPost()
addOpenTypeFeaturesFromString(builder.font, "languagesystem DFLT dflt; feature kern { pos A V -200; pos a_kana i_kana -100; } kern;")
builder.save(sys.argv[1])
PY

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>@font-face{font-family:Pairs;src:url(pairs.ttf)}body{margin:0;font:100px Pairs}div{width:max-content;height:max-content}</style>
<div id="place"></div>
<script>
// The writing mode, the orientation, the text and how long it is.
const cases = [
  ["horizontal-tb", "mixed", "AV", 180], ["horizontal-tb", "mixed", "あい", 190],
  ["vertical-rl", "mixed", "AV", 180], ["vertical-rl", "mixed", "あい", 200], ["vertical-lr", "mixed", "あいAV", 380],
  ["vertical-rl", "sideways", "AV", 180], ["vertical-rl", "sideways", "あい", 190], ["sideways-rl", "mixed", "あい", 190]
];
document.fonts.load("100px Pairs", "AVあい").then(() => {
  for (const [mode, orientation, text, want] of cases) {
    place.style.writingMode = mode;
    place.style.textOrientation = orientation;
    place.textContent = text;
    const box = place.getBoundingClientRect();
    const got = Math.round(mode === "horizontal-tb" ? box.width : box.height);
    if (got !== want)
      console.log("WRONG", mode, orientation, text, got);
  }
  console.log("DONE");
});
</script>
HTML

# The page says whether each text is as long as wanted.
timeout 30 "$browser" --run --settle-ms=500 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
failed=0
grep -q "DONE" "$work/log" || failed=1
grep -q "WRONG" "$work/log" && failed=1
grep -E "WRONG" "$work/log"
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
