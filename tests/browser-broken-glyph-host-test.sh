#!/bin/sh
# Checks on the Linux host that one glyph a web font cannot outline does not stop its page: the glyph takes its
# advance and no ink, and every other character is drawn.  Each page with such a glyph is compared, byte for byte,
# with the page of the same font whose glyph is empty.  Both kinds of outlines (glyf and CFF) are checked, in the
# text of the page.
# Last line: browser-broken-glyph-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-broken-glyph-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-broken-glyph}
[ -x "$browser" ] || { echo "browser-broken-glyph-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
failures=0

# The fonts: A, B and X as squares, the X of each "broken" font damaged and the X of each "empty" one empty.
${PYTHON:-/usr/bin/python3} -I - "$work" <<'PY' || { echo "browser-broken-glyph-host-test: FAIL (fonts)"; exit 1; }
import io, os, struct, sys
from fontTools.fontBuilder import FontBuilder
from fontTools.misc.psCharStrings import T2CharString
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont

work = sys.argv[1]
order = [".notdef", "A", "B", "X"]
metrics = {name: (800, 100) for name in order}

def common(builder):
	builder.setupCharacterMap({65: "A", 66: "B", 88: "X"})
	builder.setupHorizontalMetrics(metrics)
	builder.setupHorizontalHeader(ascent=800, descent=-200)
	builder.setupNameTable({"familyName": "Glyphs", "styleName": "Regular"})
	builder.setupOS2(sTypoAscender=800, sTypoDescender=-200, usWinAscent=800, usWinDescent=200)
	builder.setupPost()
	# A broken charstring cannot be measured for the boxes; they are left as they are.
	builder.font.recalcBBoxes = False
	data = io.BytesIO()
	builder.save(data)
	return data.getvalue()

def square():
	pen = TTGlyphPen(None)
	pen.moveTo((100, 0))
	pen.lineTo((100, 600))
	pen.lineTo((700, 600))
	pen.lineTo((700, 0))
	pen.closePath()
	return pen.glyph()

def truetype(x_glyph):
	builder = FontBuilder(1000, isTTF=True)
	builder.setupGlyphOrder(order)
	builder.setupGlyf({".notdef": TTGlyphPen(None).glyph(), "A": square(), "B": square(), "X": x_glyph})
	return common(builder)

def cff(x_program):
	builder = FontBuilder(1000, isTTF=False)
	builder.setupGlyphOrder(order)
	body = [100, 0, "rmoveto", 0, 600, 600, 0, 0, -600, "rlineto", "endchar"]
	programs = {".notdef": ["endchar"], "A": body, "B": body, "X": x_program}
	charstrings = {name: T2CharString(program=list(program)) for name, program in programs.items()}
	builder.setupCFF("Glyphs", {}, charstrings, {})
	return common(builder)

def write(name, data):
	with open(os.path.join(work, name), "wb") as out:
		out.write(data)

# The glyf glyph's instructions run past its entry.
data = truetype(square())
reader = TTFont(io.BytesIO(data)).reader
glyf_place = reader.tables["glyf"].offset
loca = reader["loca"]
if struct.unpack_from(">h", reader["head"], 50)[0]:
	start = struct.unpack_from(">I", loca, 12)[0]
else:
	start = 2 * struct.unpack_from(">H", loca, 6)[0]
broken = bytearray(data)
struct.pack_into(">H", broken, glyf_place + start + 12, 0xFFFF)
write("broken.ttf", bytes(broken))
write("empty.ttf", truetype(TTGlyphPen(None).glyph()))

# The CFF glyph calls a subroutine with no number on the stack.
write("broken.otf", cff(["callsubr", "endchar"]))
write("empty.otf", cff(["endchar"]))
PY

# Writes a page in the font and renders its picture.
render() {
	name=$1
	font=$2
	printf '%s' "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>@font-face{font-family:T;src:url($font)}</style></head><body style=\"margin:0;background:#fff;font-size:40px\"><p style=\"margin:0\"><span style=\"font-family:T\">AXB</span></p><p style=\"margin:0\">text after</p></body></html>" > "$work/$name.html"
	(cd "$work" && timeout 60 "$browser" --render --output="$name.ppm" --width=480 --height=128 "$name.html" >"$name.log" 2>&1)
}

for kind in ttf otf; do
	render "broken-$kind" "broken.$kind"
	render "empty-$kind" "empty.$kind"
	render "none-$kind" "missing.$kind"
	if [ -s "$work/broken-$kind.ppm" ] && cmp -s "$work/broken-$kind.ppm" "$work/empty-$kind.ppm"; then
		echo "ok: $kind: the page draws, the broken glyph blank"
	else
		echo "FAIL: $kind: the page draws, the broken glyph blank"
		failures=$((failures + 1))
	fi

	# The reference is the font's own picture, not the page's fallback.
	if [ -s "$work/empty-$kind.ppm" ] && ! cmp -s "$work/empty-$kind.ppm" "$work/none-$kind.ppm"; then
		echo "ok: $kind: the reference is drawn from the font"
	else
		echo "FAIL: $kind: the reference is drawn from the font"
		failures=$((failures + 1))
	fi
done

if [ $failures -eq 0 ]; then
	echo "browser-broken-glyph-host-test: PASS"
else
	echo "browser-broken-glyph-host-test: FAIL"
	exit 1
fi
