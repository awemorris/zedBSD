#!/bin/sh
# Builds libpdf for the Linux host and checks pixels of pages made here
# (tests/libpdf-page-host-test.c): images with a stencil mask, a soft mask
# and a colour-key mask, masks finer than their image, masks that name
# themselves, annotations' looks drawn over a page, and colour spaces
# (Separation and DeviceN inks, Lab, and a space that cannot be read).
# Last line: libpdf-page-host-test: PASS or FAIL.
#   sh tests/libpdf-page-host-test.sh [WORK_DIR]
# Set CC to pick the compiler (default: clang).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=libpdf-page-host-test
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/libpdf-page"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

make -s -j3 -f apps/browser/linux/Makefile CC="${CC:-clang}" \
	MIKUSCAPE_LINUX_BUILD="$out/linux" "$out/linux/lib/libpdf.so" \
	> "$out/make.log" 2>&1 || { tail -20 "$out/make.log"; echo "$name: FAIL (build libpdf)"; exit 1; }
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror \
	-I"$out/linux/include" \
	tests/libpdf-page-host-test.c \
	-L"$out/linux/lib" -lpdf -lm \
	-Wl,-rpath,"$out/linux/lib" -Wl,-rpath-link,"$out/linux/lib" \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }

# Each document is written with its expected flags and pixels (X,Y,RRGGBB, y
# from the top) in NAME.expect.  The page is 100 by 100 points.
/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import sys

OUT = sys.argv[1]


def stream(dictionary, data):
    return b"<< %s /Length %d >>\nstream\n%s\nendstream" % (dictionary, len(data), data)


def document(name, flags, pixels, resources, content, objects={}, page=b""):
    """Writes a one-page document; the objects given start at number 5."""
    every = {
        1: b"<< /Type /Catalog /Pages 2 0 R >>",
        2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R"
           b" /Resources << %s >> %s >>" % (resources, page),
        4: stream(b"", content),
    }
    every.update(objects)
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}
    for number in sorted(every):
        offsets[number] = len(out)
        out += b"%d 0 obj\n%s\nendobj\n" % (number, every[number])
    xref = len(out)
    last = max(every)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (last + 1)
    for number in range(1, last + 1):
        if number in offsets:
            out += b"%010d 00000 n \n" % offsets[number]
        else:
            out += b"0000000000 00000 f \n"
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (last + 1, xref)
    with open("%s/%s.pdf" % (OUT, name), "wb") as file:
        file.write(out)
    with open("%s/%s.expect" % (OUT, name), "w") as file:
        file.write("%d %s\n" % (flags, " ".join(pixels)))


IMAGE = b"/Type /XObject /Subtype /Image"
RGB = IMAGE + b" /BitsPerComponent 8 /ColorSpace /DeviceRGB"
GRAY = IMAGE + b" /BitsPerComponent 8 /ColorSpace /DeviceGray"
STENCIL = IMAGE + b" /BitsPerComponent 1 /ImageMask true"
DRAW = b"0 1 0 rg 0 0 100 100 re f q 100 0 0 100 0 0 cm /I Do Q"
USE = b"/XObject << /I 5 0 R >>"

# A stencil /Mask shows the image where its sample is 0; it is four times as
# fine as the image, whose one sample would otherwise show whole or not at all.
document("stencil", 0, ["12,50,ff0000", "37,50,00ff00", "62,50,ff0000", "87,50,00ff00"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /Mask 6 0 R", b"\xff\x00\x00"),
    6: stream(STENCIL + b" /Width 4 /Height 1", b"\x50")})

# The same mask with its decode array turned around shows the other half.
document("stencil-decode", 0, ["12,50,00ff00", "37,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /Mask 6 0 R", b"\xff\x00\x00"),
    6: stream(STENCIL + b" /Width 4 /Height 1 /Decode [1 0]", b"\x50")})

# A mask coarser than the image covers its samples by halves.
document("stencil-coarse", 0, ["10,50,ff0000", "40,50,0000ff", "60,50,00ff00", "90,50,00ff00"], USE, DRAW, {
    5: stream(RGB + b" /Width 4 /Height 1 /Mask 6 0 R",
              b"\xff\x00\x00\x00\x00\xff\xff\x00\x00\x00\x00\xff"),
    6: stream(STENCIL + b" /Width 2 /Height 1", b"\x40")})

# A soft mask finer than the image keeps its own steps (0, 1/3, 2/3, 1 of red over green).
document("soft-fine", 0, ["12,50,00ff00", "37,50,55aa00", "62,50,aa5500", "87,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /SMask 6 0 R", b"\xff\x00\x00"),
    6: stream(GRAY + b" /Width 4 /Height 1", b"\x00\x55\xaa\xff")})

# The soft mask wins over /Mask.
document("soft-first", 0, ["25,50,ff0000", "75,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /SMask 6 0 R /Mask 7 0 R", b"\xff\x00\x00"),
    6: stream(GRAY + b" /Width 1 /Height 1", b"\xff"),
    7: stream(STENCIL + b" /Width 1 /Height 1", b"\x80")})

# A colour-key mask is not drawn: the image is whole and the list says so.
document("color-key", 1, ["50,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /Mask [0 9 0 9 0 9]", b"\xff\x00\x00")})

# A mask that names itself, and one without samples, leave the image as it is.
document("mask-itself", 0, ["50,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /Mask 5 0 R", b"\xff\x00\x00")})
document("mask-broken", 1, ["50,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /Mask 6 0 R", b"\xff\x00\x00"),
    6: stream(STENCIL + b" /Width 99999999 /Height 99999999", b"\x00")})

# Annotations draw their normal appearance over the page, its /BBox fitted to /Rect.
GROUND = b"0.9 g 0 0 100 100 re f"
LOOK = stream(b"/Type /XObject /Subtype /Form /BBox [0 0 30 10]", b"1 0 0 rg 0 0 15 10 re f")
ANNOT = b"/Annots [5 0 R]"


def annotation(rest, rect=b"20 20 80 40", subtype=b"Widget"):
    return b"<< /Type /Annot /Subtype /%s /Rect [%s] %s >>" % (subtype, rect, rest)


document("annot", 0, ["25,70,ff0000", "60,70,e6e6e6", "25,55,e6e6e6"], b"", GROUND, {
    5: annotation(b"/F 4 /AP << /N 6 0 R >>"), 6: LOOK}, ANNOT)

# A /Rect given from its top right corner is the same place.
document("annot-rect", 0, ["25,70,ff0000", "60,70,e6e6e6"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>", b"80 40 20 20"), 6: LOOK}, ANNOT)

# The form's own matrix turns the box before it is fitted.
document("annot-matrix", 0, ["30,65,ff0000", "30,35,e6e6e6"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>", b"20 20 40 80"),
    6: stream(b"/Type /XObject /Subtype /Form /BBox [0 0 30 10] /Matrix [0 1 -1 0 0 0]",
              b"1 0 0 rg 0 0 15 10 re f")}, ANNOT)

# A page turned clockwise turns its annotations with it.
document("annot-turned", 0, ["30,35,ff0000", "30,65,e6e6e6"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>"), 6: LOOK}, ANNOT + b" /Rotate 90")

# /AS chooses one of several looks; without it, or when it names none, nothing is drawn.
document("annot-state", 0, ["25,70,ff0000"], b"", GROUND, {
    5: annotation(b"/AS /On /AP << /N << /On 6 0 R /Off 7 0 R >> >>"), 6: LOOK,
    7: stream(b"/Type /XObject /Subtype /Form /BBox [0 0 30 10]", b"0 0 1 rg 0 0 30 10 re f")}, ANNOT)
document("annot-no-state", 0, ["25,70,e6e6e6"], b"", GROUND, {
    5: annotation(b"/AP << /N << /On 6 0 R >> >>"), 6: LOOK}, ANNOT)

# Hidden (2), not for viewing (32), a pop-up, one without a look, and one of no size are not drawn.
document("annot-hidden", 0, ["25,70,e6e6e6"], b"", GROUND, {
    5: annotation(b"/F 2 /AP << /N 6 0 R >>"), 6: LOOK}, ANNOT)
document("annot-no-view", 0, ["25,70,e6e6e6"], b"", GROUND, {
    5: annotation(b"/F 32 /AP << /N 6 0 R >>"), 6: LOOK}, ANNOT)
document("annot-popup", 0, ["25,70,e6e6e6"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>", subtype=b"Popup"), 6: LOOK}, ANNOT)
document("annot-plain", 0, ["25,70,e6e6e6"], b"", GROUND, {5: annotation(b"")}, ANNOT)
document("annot-flat", 0, ["25,70,e6e6e6"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>", b"20 20 20 40"), 6: LOOK}, ANNOT)

# What the page leaves behind (an open q, a matrix, a clip, an open text object) does not reach them.
document("annot-after", 0, ["25,70,ff0000", "60,70,e6e6e6"], b"",
         GROUND + b" q 0.1 0 0 0.1 0 0 cm 0 0 10 10 re W n 7 Tr BT", {
    5: annotation(b"/AP << /N 6 0 R >>"), 6: LOOK}, ANNOT)

# A highlight multiplies: yellow over the gray ground.
document("annot-multiply", 0, ["50,70,e6e600"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>", subtype=b"Highlight"),
    6: stream(b"/Type /XObject /Subtype /Form /BBox [0 0 30 10]"
              b" /Resources << /ExtGState << /M << /BM /Multiply >> >> >>",
              b"/M gs 1 1 0 rg 0 0 30 10 re f")}, ANNOT)

# Broken entries are left out on their own, and the good one is drawn.
document("annot-broken", 0, ["25,70,ff0000"], b"", GROUND, {
    5: annotation(b"/AP << /N 6 0 R >>"), 6: LOOK,
    7: annotation(b"/AP << /N 8 0 R >>", b"20 20 80"), 8: LOOK},
    b"/Annots [99 0 R (text) 7 0 R 5 0 R null]")

# Colours in a Separation space go through its function into the alternate space.
def spaces(*names):
    return b"/ColorSpace << " + b" ".join(b"/S%d %s" % pair for pair in enumerate(names)) + b" >>"


LEFT = b" 0 0 50 100 re f "
RIGHT = b" 50 0 50 100 re f"
INK = b"<< /FunctionType 2 /Domain [0 1] /C0 [0 0 0 0] /C1 [0 0 0 1] /N 1 >>"
ORANGE = b"<< /FunctionType 2 /Domain [0 1] /C0 [1 1 1] /C1 [1 0.5 0] /N 1 >>"
BLACK = b"[/Separation /Black /DeviceCMYK 5 0 R]"
document("ink", 0, ["25,50,000000", "75,50,808080"], spaces(BLACK),
         b"/S0 cs 1 scn" + LEFT + b"0.5 scn" + RIGHT, {5: INK})

# No ink is white, and a new space starts at full ink.
document("ink-none", 0, ["25,50,ffffff", "75,50,000000"], spaces(BLACK),
         b"0 0 100 100 re f /S0 cs 0 scn" + LEFT + b"1 0 0 rg /S0 cs" + RIGHT, {5: INK})
document("spot", 0, ["25,50,ff8000", "75,50,ffffff"], spaces(b"[/Separation /Spot /DeviceRGB 5 0 R]"),
         b"/S0 cs 1 scn" + LEFT + b"0 scn" + RIGHT, {5: ORANGE})

# The stroke has its own, and q and Q keep both.
document("ink-stroke", 0, ["25,50,ff8000", "75,50,000000"],
         spaces(b"[/Separation /Spot /DeviceRGB 5 0 R]", b"[/Separation /Black /DeviceCMYK 6 0 R]"),
         b"/S0 CS 1 SCN 50 w q /S1 CS 1 SCN 75 0 m 75 100 l S Q 1 SCN 25 0 m 25 100 l S", {5: ORANGE, 6: INK})

# A DeviceN space of one ink is read as a Separation space.
document("ink-n", 0, ["50,50,000000"], spaces(b"[/DeviceN [/Black] /DeviceCMYK 5 0 R]"),
         b"/S0 cs 1 scn 0 0 100 100 re f", {5: INK})

# A function the reader does not evaluate shows the ink as gray, and the list says so.
CALCULATOR = stream(b"/FunctionType 4 /Domain [0 1] /Range [0 1 0 1 0 1]", b"{dup 0.5 mul exch dup}")
document("ink-calculator", 1, ["25,50,000000", "75,50,808080"],
         spaces(b"[/Separation /Spot /DeviceRGB 5 0 R]"),
         b"/S0 cs 1 scn" + LEFT + b"0.5 scn" + RIGHT, {5: CALCULATOR})
document("ink-two", 1, ["25,50,808080", "75,50,ffffff"],
         spaces(b"[/DeviceN [/Cyan /Spot] /DeviceRGB 5 0 R]"),
         b"/S0 cs 0.5 0 scn" + LEFT + b"0 0 scn" + RIGHT, {5: CALCULATOR})

# Lab, by itself and as the alternate space.
LAB = b"[/Lab << /WhitePoint [0.9642 1 0.8249] /Range [-128 127 -128 127] >>]"
document("lab", 0, ["25,50,777777", "75,50,c33133"], spaces(LAB),
         b"/S0 cs 50 0 0 scn" + LEFT + b"45 58 36 scn" + RIGHT)
document("ink-lab", 0, ["25,50,c33133", "75,50,ffffff"], spaces(b"[/Separation /Red " + LAB + b" 5 0 R]"),
         b"/S0 cs 1 scn" + LEFT + b"0 scn" + RIGHT, {
    5: b"<< /FunctionType 2 /Domain [0 1] /C0 [100 0 0] /C1 [45 58 36] /N 1 >>"})

# A space the reader cannot read paints nothing, whatever colour came before.
document("space-unknown", 1, ["25,50,ffffff", "75,50,ffffff"], spaces(b"[/Unknown 1]"),
         b"/S0 cs 1 scn" + LEFT + b"0 scn" + RIGHT)
PY

failures=0
for expect in "$out"/*.expect; do
	document="${expect%.expect}"
	"$out/test" "$document.pdf" $(cat "$expect") || failures=$((failures + 1))
done
if [ "$failures" -ne 0 ]; then
	echo "$name: FAIL ($failures documents)"
	exit 1
fi
echo "$name: PASS"
