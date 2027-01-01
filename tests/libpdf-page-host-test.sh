#!/bin/sh
# Builds libpdf for the Linux host and checks pixels of pages made here
# (tests/libpdf-page-host-test.c): images with a stencil mask, a soft mask
# and a colour-key mask, masks finer than their image, and masks that name
# themselves.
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
