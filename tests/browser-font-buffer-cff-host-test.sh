#!/bin/sh
# Checks that a FontFace made from the bytes of an OpenType font with CFF
# outlines loads and gives its glyphs' widths, and that bytes of no font fail.
# Last line: browser-font-buffer-cff-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-buffer-cff-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-font-buffer-cff}
name=browser-font-buffer-cff-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A font of one letter, 3 em wide.
/usr/bin/python3 -I - "$work/page.html" <<'PY' || { echo "$name: FAIL (font)"; exit 1; }
import base64, io, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.t2CharStringPen import T2CharStringPen

pen = T2CharStringPen(3000, None)
for step, point in enumerate(((100, 0), (100, 700), (2900, 700), (2900, 0))):
    (pen.moveTo if step == 0 else pen.lineTo)(point)
pen.closePath()
glyph = pen.getCharString()
build = FontBuilder(1000, isTTF=False)
build.setupGlyphOrder(['.notdef', 'A'])
build.setupCharacterMap({0x41: 'A'})
build.setupCFF('Wide', {}, {'.notdef': glyph, 'A': glyph}, {})
build.setupHorizontalMetrics({'.notdef': (3000, 100), 'A': (3000, 100)})
build.setupHorizontalHeader(ascent=800, descent=-200)
build.setupNameTable({'familyName': 'Wide', 'styleName': 'Regular'})
build.setupOS2()
build.setupPost()
out = io.BytesIO()
build.save(out)
data = base64.b64encode(out.getvalue()).decode()
PAGE = '''<!DOCTYPE html><body style="margin:0"><span id="s" style="font:10px W">A</span><script>
(async function () {
  var bytes = Uint8Array.from(atob('%s'), function (c) { return c.charCodeAt(0); }), face = new FontFace('W', bytes.buffer), other;
  document.fonts.add(face);
  try { await face.load(); } catch (e) { console.log('RES load ' + e.message); }
  console.log('RES status ' + face.status + ' ' + s.getBoundingClientRect().width);
  other = new FontFace('X', new Uint8Array([0x4F, 0x54, 0x54, 0x58, 0]).buffer);
  console.log('RES other ' + other.status);
})();
</script>'''
open(sys.argv[1], 'w').write(PAGE.replace('%s', data))
PY

timeout 60 "$browser" --run --settle-ms=3000 "$work/page.html" > "$work/out.txt" 2>&1
printf 'RES status loaded 30\nRES other error\n' > "$work/want.txt"
if grep '^RES ' "$work/out.txt" | diff - "$work/want.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
