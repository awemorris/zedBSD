#!/bin/sh
# Builds libpdf for the Linux host and checks pixels of pages made here
# (tests/libpdf-page-host-test.c): images with a stencil mask, a soft mask
# and a colour-key mask, masks finer than their image, masks that name
# themselves, annotations' looks drawn over a page, colour spaces
# (Separation and DeviceN inks, Lab, and a space that cannot be read) for
# paths and for images, and the soft masks an ExtGState names.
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

# Colours through PostScript calculator functions, of one input and of two.
def program(text, inputs=1, outputs=3):
    """A calculator function with every input and output from 0 to 1."""
    return stream(b"/FunctionType 4 /Domain [%s] /Range [%s]" % (b"0 1 " * inputs, b"0 1 " * outputs), text)


SPOT = b"[/Separation /Spot /DeviceRGB 5 0 R]"
TWO = b"[/DeviceN [/Cyan /Spot] /DeviceRGB 5 0 R]"
document("ink-calculator", 0, ["25,50,80ffff", "75,50,408080"], spaces(SPOT),
         b"/S0 cs 1 scn" + LEFT + b"0.5 scn" + RIGHT, {5: program(b"{dup 0.5 mul exch dup}")})
document("ink-two", 1, ["25,50,808080", "75,50,ffffff"], spaces(TWO),
         b"/S0 cs 0.5 0 scn" + LEFT + b"0 0 scn" + RIGHT, {5: program(b"{dup 0.5 mul exch dup}")})
document("ink-two-program", 0, ["25,50,80cc66", "75,50,008000"], spaces(TWO),
         b"/S0 cs 0.5 0.2 scn" + LEFT + b"1 0.5 scn" + RIGHT, {
    5: program(b"{1 exch sub exch 1 exch sub exch % both let through\n 2 copy mul}", 2)})
document("ink-condition", 0, ["25,50,ff0000", "75,50,0000ff"], spaces(SPOT),
         b"/S0 cs 1 scn" + LEFT + b"0.25 scn" + RIGHT, {
    5: program(b"{0.5 gt{1 0 0}{0 0 1}ifelse}")})
document("ink-program-open", 1, ["25,50,000000", "75,50,bfbfbf"], spaces(SPOT),
         b"/S0 cs 1 scn" + LEFT + b"0.25 scn" + RIGHT, {5: program(b"{dup dup")})
document("ink-program-empty", 1, ["25,50,000000", "75,50,bfbfbf"], spaces(SPOT),
         b"/S0 cs 1 scn" + LEFT + b"0.25 scn" + RIGHT, {5: program(b"{pop pop 0 0 0}")})
document("ink-program-range", 0, ["25,50,ffff00", "75,50,ffff00"], spaces(SPOT),
         b"/S0 cs 1 scn" + LEFT + b"0.25 scn" + RIGHT, {5: program(b"{pop 1 7 -2}")})
document("shading-program", 0, ["25,50,ff0000", "75,50,0000ff"],
         b"/Shading << /H << /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Function 5 0 R >> >>",
         b"/H sh", {5: program(b"{0.5 lt {1 0 0} {0 0 1} ifelse}")})
# Twenty thousand colours of sixteen thousand steps are more than a page may take.
document("ink-program-long", 1, ["5,50,0000ff", "95,50,000000"], spaces(SPOT),
         b"/S0 cs 1 scn 0 0 10 100 re f " + b"0.99 scn 1 scn " * 10000 + b"90 0 10 100 re f",
         {5: program(b"{" + b"0 add " * 8000 + b"0 exch 0 exch}")})

# Colours through tables of samples, of one input and of two.

def samples(size, data, bits=8):
    return stream(b"/FunctionType 0 /Domain [%s] /Range [0 1 0 1 0 1] /Size [%s] /BitsPerSample %d" % (b"0 1 " * len(size.split()), size, bits), data)


document("ink-samples", 0, ["25,50,ff8000", "75,50,ffe6cc"], spaces(SPOT),
         b"/S0 cs 1 scn" + LEFT + b"0.2 scn" + RIGHT, {5: samples(b"2", b"\xff\xff\xff\xff\x80\x00")})
CORNERS = b"\xff\xff\xff\xff\x00\x00\x00\x00\xff\x00\x00\x00"
document("ink-two-samples", 0, ["25,50,ff8080", "75,50,804080"], spaces(TWO),
         b"/S0 cs 0.5 0 scn" + LEFT + b"0.5 0.5 scn" + RIGHT, {5: samples(b"2 2", CORNERS)})
document("ink-two-corners", 0, ["25,50,ff0000", "75,50,0000ff"], spaces(TWO),
         b"/S0 cs 1 0 scn" + LEFT + b"0 1 scn" + RIGHT, {5: samples(b"2 2", CORNERS)})
document("ink-samples-short", 1, ["25,50,808080", "75,50,404040"], spaces(TWO),
         b"/S0 cs 0.5 0 scn" + LEFT + b"0.5 0.5 scn" + RIGHT, {5: samples(b"2 2", CORNERS[:-1])})
document("ink-samples-large", 1, ["25,50,808080", "75,50,404040"], spaces(TWO),
         b"/S0 cs 0.5 0 scn" + LEFT + b"0.5 0.5 scn" + RIGHT, {5: samples(b"999999999 999999999", CORNERS)})
# A size of thirty-one digits leaves the ink to its gray approximation.
document("ink-samples-huge", 1, ["25,50,808080", "75,50,404040"], spaces(TWO),
         b"/S0 cs 0.5 0 scn" + LEFT + b"0.5 0.5 scn" + RIGHT, {5: samples(b"1" + b"0" * 30 + b" 2", CORNERS)})

# Lab, by itself and as the alternate space.
LAB = b"[/Lab << /WhitePoint [0.9642 1 0.8249] /Range [-128 127 -128 127] >>]"
document("lab", 0, ["25,50,777777", "75,50,c33133"], spaces(LAB),
         b"/S0 cs 50 0 0 scn" + LEFT + b"45 58 36 scn" + RIGHT)
document("ink-lab", 0, ["25,50,c33133", "75,50,ffffff"], spaces(b"[/Separation /Red " + LAB + b" 5 0 R]"),
         b"/S0 cs 1 scn" + LEFT + b"0 scn" + RIGHT, {
    5: b"<< /FunctionType 2 /Domain [0 1] /C0 [100 0 0] /C1 [45 58 36] /N 1 >>"})

# Images in the spaces with a conversion of their own.
def image(space, width, data, more=b"", bits=8):
    return stream(IMAGE + b" /Width %d /Height 1 /BitsPerComponent %d /ColorSpace %s %s" % (width, bits, space, more), data)


INKS = b"[/Separation /Black /DeviceCMYK 6 0 R]"
PAIR = b"[/DeviceN [/Cyan /Spot] /DeviceRGB 6 0 R]"
BOTH = program(b"{1 exch sub exch 1 exch sub exch 2 copy mul}", 2)
document("image-ink", 0, ["12,50,ffffff", "37,50,000000", "62,50,7f7f7f", "87,50,cccccc"], USE, DRAW, {
    5: image(INKS, 4, b"\x00\xff\x80\x33"), 6: INK})
document("image-ink-bit", 0, ["25,50,000000", "75,50,ffffff"], USE, DRAW, {
    5: image(INKS, 2, b"\x40", b"/Decode [1 0]", 1), 6: INK})
document("image-lab", 0, ["25,50,777777", "75,50,c43133"], USE, DRAW, {
    5: image(LAB, 2, b"\x80\x80\x80\x73\xba\xa4")})
document("image-inks", 0, ["25,50,7fcc66", "75,50,00ff00"], USE, DRAW, {
    5: image(PAIR, 2, b"\x80\x33\xff\x00"), 6: BOTH})
document("image-indexed-ink", 0, ["25,50,ffffff", "75,50,000000"], USE, DRAW, {
    5: image(b"[/Indexed " + INKS + b" 1 <00FF>]", 2, b"\x40", b"", 1), 6: INK})
document("image-indexed-lab", 0, ["25,50,c43133", "75,50,777777"], USE, DRAW, {
    5: image(b"[/Indexed " + LAB + b" 1 <808080 73BAA4>]", 2, b"\x80", b"", 1)})
document("image-indexed-cmyk", 0, ["25,50,00ffff", "75,50,7f7f7f"], USE, DRAW, {
    5: image(b"[/Indexed /DeviceCMYK 1 <FF000000 00000080>]", 2, b"\x40", b"", 1)})
document("image-inks-broken", 1, ["25,50,666666", "75,50,000000"], USE, DRAW, {
    5: image(PAIR, 2, b"\x80\x33\xff\x00"), 6: program(b"{pop pop pop}", 2)})
document("image-unknown", 1, ["25,50,00ff00", "75,50,00ff00"], USE, DRAW, {
    5: image(b"[/Unknown 1]", 2, b"\x00\xff")})
# The page is narrower than the image, so a pixel at an edge takes in the next row too; the edge rows are doubled.
ROWS = [b"\x00\x66" * 256] * 2 + [b"".join(bytes([y, x]) for x in range(256)) for y in range(2, 98)] + [b"\x00\x33" * 256] * 2
document("image-inks-long", 1, ["50,0,ff9999", "50,99,cccccc"], USE, DRAW, {
    5: stream(IMAGE + b" /Width 256 /Height 100 /BitsPerComponent 8 /ColorSpace " + PAIR, b"".join(ROWS)),
    6: program(b"{" + b"0 add " * 8000 + b"1 exch sub exch 1 exch sub exch 2 copy mul}", 2)})

# JPEGs whose samples are inks: 16 by 8, one half 0 and the other 255.
JPEG_ONE = bytes.fromhex("ffd8ffe000104a46494600010100000100010000ffdb0043000201010101010201010102020202020403020202020504040304060506060605060606070908060709070606080b08090a0a0a0a0a06080b0c0b0a0c090a0a0affc0000b080008001001011100ffc4001400010000000000000000000000000000000affc40014100100000000000000000000000000000000ffda0008010100003f003fe7f8ffd9")
JPEG_FOUR = bytes.fromhex("ffd8ffee000e41646f626500640000000000ffdb0043000201010101010201010102020202020403020202020504040304060506060605060606070908060709070606080b08090a0a0a0a0a06080b0c0b0a0c090a0a0affc000140800080010044311004d11005911004b1100ffc400160001010100000000000000000000000000090a00ffc40014100100000000000000000000000000000000ffda000e0443004d0059004b00003f007f13fe7f0fe200d7f8ccffd9")


def jpeg(space, data, more=b""):
    return stream(IMAGE + b" /Width 16 /Height 8 /BitsPerComponent 8 /Filter /DCTDecode /ColorSpace %s %s" % (space, more), data)


document("jpeg-ink", 0, ["25,50,ffffff", "75,50,000000"], USE, DRAW, {
    5: jpeg(INKS, JPEG_ONE), 6: INK})
document("jpeg-ink-decode", 0, ["25,50,000000", "75,50,ffffff"], USE, DRAW, {
    5: jpeg(INKS, JPEG_ONE, b"/Decode [1 0]"), 6: INK})
document("jpeg-inks", 0, ["25,50,ffff00", "75,50,00ffff"], USE, DRAW, {
    5: jpeg(b"[/DeviceN [/A /B /C /D] /DeviceRGB 6 0 R]", JPEG_FOUR), 6: program(b"{pop exch}", 4)})
document("jpeg-gray", 0, ["25,50,000000", "75,50,ffffff"], USE, DRAW, {5: jpeg(b"/DeviceGray", JPEG_ONE)})
document("jpeg-count", 1, ["25,50,000000", "75,50,ffffff"], USE, DRAW, {
    5: jpeg(PAIR, JPEG_ONE), 6: BOTH})

# A transparency group starts opaque and Normal, and the state it is drawn in applies to its result.
def form(content, more=b"", resources=b"", box=b"0 0 100 100"):
    return stream(b"/Type /XObject /Subtype /Form /BBox [%s] /Resources << %s >> %s" % (box, resources, more), content)


GROUP = b"/Group << /S /Transparency /CS /DeviceRGB >>"
WHOLE = b" 0 0 100 100 re f "
PLAIN = b"/ExtGState << /O << /ca 1 /CA 1 /BM /Normal >> >>"
STATES = b"/ExtGState << /A << /ca 0.4 >> /B << /BM /Multiply >> >> /XObject << /F 5 0 R >>"
document("group-alpha", 0, ["25,50,ff9999", "75,50,9999ff"], STATES,
         b"/A gs /F Do 0 0 1 rg 50 0 50 100 re f", {5: form(b"/O gs 1 0 0 rg 0 0 50 100 re f", GROUP, PLAIN)})
document("group-stroke", 0, ["50,50,ff9999"], STATES, b"/A gs /F Do", {
    5: form(b"/O gs 1 0 0 RG 200 w 0 50 m 100 50 l S", GROUP, PLAIN)})
document("group-blend", 0, ["50,50,00ff00"], STATES, b"1 1 0 rg" + WHOLE + b"/B gs /F Do", {
    5: form(b"/O gs 0 1 1 rg" + WHOLE, GROUP, PLAIN)})
document("group-in-group", 0, ["50,50,ffd6d6"], STATES, b"/A gs /F Do", {
    5: form(b"/A gs /F Do", GROUP, b"/ExtGState << /A << /ca 0.4 >> >> /XObject << /F 6 0 R >>"),
    6: form(b"/O gs 1 0 0 rg" + WHOLE, GROUP, PLAIN)})
document("form-plain", 0, ["50,50,ff0000"], STATES, b"/A gs /F Do", {
    5: form(b"/O gs 1 0 0 rg" + WHOLE, b"", PLAIN)})

# A soft mask lets its group's light, or its alpha, through.
def masked(more=b"", kind=b"/Luminosity"):
    return b"/ExtGState << /M << /SMask << /S %s /G 5 0 R %s >> >> /N << /SMask /None >> >>" % (kind, more)


HALVES = form(b"1 g 0 0 50 100 re f 0.4 g 50 0 50 100 re f", GROUP)
BLUE = b"0 0 1 rg"
document("smask", 0, ["25,50,0000ff", "75,50,9999ff"], masked(), b"/M gs " + BLUE + WHOLE, {5: HALVES})
document("smask-color", 0, ["50,50,b2b2ff"], masked(), b"/M gs " + BLUE + WHOLE, {5: form(b"1 0 0 rg" + WHOLE, GROUP)})
document("smask-outside", 0, ["25,50,0000ff", "75,50,ffffff"], masked(), b"/M gs " + BLUE + WHOLE, {
    5: form(b"1 g" + WHOLE, GROUP, box=b"0 0 50 100")})
document("smask-alpha", 0, ["25,50,0000ff", "75,50,ffffff"], masked(kind=b"/Alpha"), b"/M gs " + BLUE + WHOLE, {
    5: form(b"0 g 0 0 50 100 re f", GROUP)})
document("smask-none", 0, ["25,50,0000ff", "75,50,ff0000"], masked(),
         b"q /M gs " + BLUE + WHOLE + b"Q 1 0 0 rg 50 0 50 50 re f /M gs /N gs 50 50 50 50 re f", {5: HALVES})
document("smask-matrix", 0, ["12,50,0000ff", "37,50,9999ff", "75,50,ffffff"], masked(),
         b"q 0.5 0 0 1 0 0 cm /M gs Q q 0.5 0 0 1 0 0 cm /M gs 2 0 0 1 0 0 cm " + BLUE + WHOLE + b"Q", {5: HALVES})
document("smask-group", 0, ["25,50,0000ff", "75,50,9999ff"], masked() + b"/XObject << /F 6 0 R >>", b"/M gs /F Do", {
    5: HALVES, 6: form(b"/N gs " + BLUE + WHOLE, GROUP, masked())})
document("smask-twice", 0, ["25,50,0000ff", "75,50,d6d6ff"], masked() + b"/XObject << /F 6 0 R >>", b"/M gs /F Do", {
    5: HALVES, 6: form(b"/M gs " + BLUE + WHOLE, GROUP, masked())})
document("smask-image", 0, ["25,50,ff0000", "75,50,ff9999"], masked() + USE.replace(b"5 0", b"6 0"), b"/M gs 100 0 0 100 0 0 cm /I Do", {
    5: HALVES, 6: stream(RGB + b" /Width 1 /Height 1", b"\xff\x00\x00")})
# An image with its own soft mask takes that one in place of gs's; the mask of a group around it stays.
OWN = stream(RGB + b" /Width 1 /Height 1 /SMask 7 0 R", b"\xff\x00\x00")
OWN_MASK = stream(GRAY + b" /Width 2 /Height 1", b"\x66\xff")
document("smask-own", 0, ["25,50,ff9999", "75,50,ff0000"], masked() + USE.replace(b"5 0", b"6 0"), b"/M gs 100 0 0 100 0 0 cm /I Do", {
    5: HALVES, 6: OWN, 7: OWN_MASK})
document("smask-own-group", 0, ["25,50,ff9999", "75,50,ff9999"], masked() + b"/XObject << /F 8 0 R >>", b"/M gs /F Do", {
    5: HALVES, 6: OWN, 7: OWN_MASK,
    8: form(b"/M gs 100 0 0 100 0 0 cm /I Do", GROUP, masked() + USE.replace(b"5 0", b"6 0"))})
document("smask-itself", 1, ["25,50,0000ff"], masked(), b"/M gs " + BLUE + WHOLE, {
    5: form(b"/M gs 1 g" + WHOLE, GROUP, masked())})
document("smask-broken", 1, ["50,50,0000ff"], masked(), b"/M gs " + BLUE + WHOLE, {5: b"<< >>"})

# The mask's backdrop is its light where the group paints nothing, and its transfer function changes the levels.
document("smask-backdrop", 0, ["25,50,ffffff", "75,50,0000ff"], masked(b"/BC [1 1 1]"), b"/M gs " + BLUE + WHOLE, {
    5: form(b"0 g 0 0 50 100 re f", GROUP)})
document("smask-backdrop-outside", 0, ["25,50,ffffff", "75,50,0000ff"], masked(b"/BC [1 1 1]"), b"/M gs " + BLUE + WHOLE, {
    5: form(b"0 g" + WHOLE, GROUP, box=b"0 0 50 100")})
TURN = b"/TR << /FunctionType 2 /Domain [0 1] /C0 [1] /C1 [0] /N 1 >>"
document("smask-transfer", 0, ["25,50,ffffff", "75,50,6666ff"], masked(TURN), b"/M gs " + BLUE + WHOLE, {5: HALVES})
document("smask-transfer-alpha", 0, ["25,50,ffffff", "75,50,0000ff"], masked(TURN, b"/Alpha"), b"/M gs " + BLUE + WHOLE, {
    5: form(b"0 g 0 0 50 100 re f", GROUP)})
document("smask-identity", 0, ["25,50,0000ff", "75,50,9999ff"], masked(b"/TR /Identity"), b"/M gs " + BLUE + WHOLE, {5: HALVES})

# A range of samples left out of an image.
document("color-key", 0, ["25,50,ff0000", "75,50,00ff00"], USE, DRAW, {
    5: stream(RGB + b" /Width 2 /Height 1 /Mask [0 9 0 9 0 9]", b"\xff\x00\x00\x09\x00\x09")})
document("color-key-gray", 0, ["25,50,00ff00", "75,50,c8c8c8"], USE, DRAW, {
    5: stream(GRAY + b" /Width 2 /Height 1 /Mask [100 100]", b"\x64\xc8")})
document("color-key-indexed", 0, ["25,50,ff0000", "75,50,00ff00"], USE, DRAW, {
    5: image(b"[/Indexed /DeviceRGB 1 <FF0000 0000FF>]", 2, b"\x40", b"/Mask [1 1]", 1)})
document("color-key-ink", 0, ["25,50,00ff00", "75,50,000000"], USE, DRAW, {
    5: image(INKS, 2, b"\x00\xff", b"/Mask [0 0]"), 6: INK})
document("color-key-wide", 0, ["25,50,00ff00", "75,50,808080"], USE, DRAW, {
    5: image(b"/DeviceGray", 2, b"\xff\xff\x80\x00", b"/Mask [65280 65535]", 16)})
document("color-key-jpeg", 0, ["25,50,00ff00", "75,50,ffffff"], USE, DRAW, {
    5: jpeg(b"/DeviceGray", JPEG_ONE, b"/Mask [0 8]")})
document("color-key-short", 1, ["50,50,ff0000"], USE, DRAW, {
    5: stream(RGB + b" /Width 1 /Height 1 /Mask [0 9 0 9]", b"\xff\x00\x00")})

# Shadings in the spaces with a conversion of their own.
def shading(space, text, outputs):
    return {5: b"<< /ShadingType 2 /ColorSpace %s /Coords [0 0 100 0] /Function 7 0 R >>" % space, 6: INK,
            7: stream(b"/FunctionType 4 /Domain [0 1] /Range [%s]" % (b"-200 200 " * outputs), text)}


SHADE = b"/Shading << /H 5 0 R >>"
SHOW = b"0 1 0 rg" + WHOLE + b"/H sh"
document("shading-ink", 0, ["25,50,000000", "75,50,ffffff"], SHADE, SHOW, shading(INKS, b"{0.5 lt {1} {0} ifelse}", 1))
document("shading-lab", 0, ["25,50,c33133", "75,50,777777"], SHADE, SHOW,
         shading(LAB, b"{0.5 lt {45 58 36} {50 0 0} ifelse}", 3))
document("shading-inks", 0, ["25,50,00ffff", "75,50,ff00ff"], SHADE, SHOW,
         {**shading(PAIR, b"{0.5 lt {1 0} {0 1} ifelse}", 2), 6: program(b"{1 exch sub exch 1 exch sub exch 1}", 2)})
document("shading-ink-broken", 1, ["25,50,000000", "75,50,ffffff"], SHADE, SHOW,
         {**shading(INKS, b"{0.5 lt {1} {0} ifelse}", 1), 6: program(b"{pop pop}")})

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
