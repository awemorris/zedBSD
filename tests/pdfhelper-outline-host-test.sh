#!/bin/sh
# Builds the PDF helper's conversation (serve.c, protocol.c) and
# tests/pdfhelper-outline-host-test.c with the sanitizers on the Linux host and
# checks its answers for a document's outline and for the picture at a point of
# a page, on documents made here.
# Last line: pdfhelper-outline-host-test: PASS or FAIL.
#   sh tests/pdfhelper-outline-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux browser build directory (default build/browser-linux),
# built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfhelper-outline-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/pdfhelper-outline"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"

${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -I"$build_root/include" \
	tests/pdfhelper-outline-host-test.c \
	userland/desktop/pdfhelper/serve.c \
	userland/desktop/pdfhelper/protocol.c \
	-L"$build_root/lib" -lpdf -lm -lpthread \
	-Wl,-rpath,"$build_root/lib" -Wl,-rpath-link,"$build_root/lib" \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import sys


def write(path, objects):
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}
    last = max(objects)
    for number in sorted(objects):
        offsets[number] = len(out)
        out += b"%d 0 obj\n" % number + objects[number] + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (last + 1)
    for number in range(1, last + 1):
        if number in offsets:
            out += b"%010d 00000 n \n" % offsets[number]
        else:
            out += b"0000000000 00000 f \n"
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (last + 1, xref)
    with open(path, "wb") as file:
        file.write(out)


def document(catalog, items):
    """Three letter pages (the last turned) and the outline's objects from number 10."""
    objects = {
        1: b"<< /Type /Catalog /Pages 2 0 R %s >>" % catalog,
        2: b"<< /Type /Pages /Count 3 /Kids [ 3 0 R 4 0 R 5 0 R ] >>",
        3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
        4: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>",
        5: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Rotate 90 >>",
    }
    objects.update(items)
    return objects


def item(title, rest):
    head = b"" if title is None else b"/Title %s " % title
    return b"<< %s%s >>" % (head, rest)


def siblings(count, title, rest):
    """An outline of count rows of one depth."""
    objects = {10: b"<< /Type /Outlines /First 11 0 R >>"}
    for index in range(count):
        next_one = b"/Next %d 0 R" % (12 + index) if index < count - 1 else b""
        objects[11 + index] = item(title, rest + next_one)
    return objects


out = sys.argv[1]
named = b"/Dests << /named [4 0 R /XYZ 0 100 0] >>"

# Three chapters of two sections, the outline asked to be shown.
write(out + "/tree.pdf", document(b"/Outlines 10 0 R /PageMode /UseOutlines " + named, {
    10: b"<< /Type /Outlines /First 11 0 R /Last 13 0 R /Count 9 >>",
    11: item(b"(Chapter 1)", b"/Dest [3 0 R /XYZ 0 792 0] /A << /S /URI /URI (http://x/) >> /First 14 0 R /Next 12 0 R"),
    12: item(b"<FEFF7B2C00327AE0>", b"/Dest /named /Count -2 /First 16 0 R /Next 13 0 R"),
    13: item(b"()", b"/Dest [5 0 R /XYZ 0 400 0] /Count 2 /First 18 0 R"),
    14: item(b"(Section 1.1)", b"/Dest [3 0 R /FitH 600] /Next 15 0 R"),
    15: item(b"(Section 1.2)", b"/A << /S /GoTo /D [4 0 R /XYZ 0 400 null] >>"),
    16: item(b"(\\215A\\216 \\205 \\240)", b"/A << /S /URI /URI (http://x/) >> /Next 17 0 R"),
    17: item(b"(  line\\r\\nbreak\\t )", b"/Dest [99 0 R /Fit]"),
    18: item(None, b"/Next 19 0 R"),
    19: item(b"<EFBBBF636166C3A9>", b"/Dest [4 0 R /Fit]"),
}))

write(out + "/none.pdf", document(b"", {}))

# More rows than one answer has, and more bytes of titles than one answer has.
write(out + "/many.pdf", document(b"/Outlines 10 0 R", siblings(20000, b"(m)", b"/Dest [3 0 R /Fit] ")))
write(out + "/long.pdf", document(b"/Outlines 10 0 R", siblings(500, b"(" + b"a" * 1000 + b")", b"")))

# One letter page with a picture of 100 by 100 samples drawn from (100,100) to (200,200).
content = b"q 100 0 0 100 100 100 cm /Im1 Do Q"
samples = b"\x80" * (100 * 100)
write(out + "/image.pdf", {
    1: b"<< /Type /Catalog /Pages 2 0 R >>",
    2: b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>",
    3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /XObject << /Im1 5 0 R >> >>"
       b" /Contents 4 0 R >>",
    4: b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content),
    5: b"<< /Type /XObject /Subtype /Image /Width 100 /Height 100 /ColorSpace /DeviceGray /BitsPerComponent 8"
       b" /Length %d >>\nstream\n%s\nendstream" % (len(samples), samples),
})
PY

if timeout 300 "$out/test" "$out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
