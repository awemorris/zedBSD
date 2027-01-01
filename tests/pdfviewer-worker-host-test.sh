#!/bin/sh
# Builds PDF Viewer's worker (worker.c with reader.c, talk.c, helper-child.c)
# and tests/pdfviewer-worker-host-test.c on the Linux host, with the thread
# sanitizer and with the address sanitizer, each to start the real
# keiland-pdf and tests/pdfviewer-fake-helper.c (built without a sanitizer,
# whose memory is past the helper's limit).  Needs qpdf to encrypt a document.
# Last line: pdfviewer-worker-host-test: PASS or FAIL.
#   sh tests/pdfviewer-worker-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux browser build directory (default build/browser-linux),
# built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-worker-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/pdfviewer-worker"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
build_root="$(cd "$build_root" && pwd -P)" || { echo "$name: FAIL (no build directory)"; exit 1; }
command -v qpdf > /dev/null || { echo "$name: FAIL (no qpdf)"; exit 1; }

# The documents: one page, two pages of different sizes, one with a rectangle,
# text and images, one with an outline, one whose fake helper ends at a tile,
# and two the fake helper says nothing about, one of them large enough that
# it is still being sent.
/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import os
import sys

work = sys.argv[1]


def assemble(bodies):
    """The objects in order, with their table."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = []
    for number, body in enumerate(bodies, 1):
        offsets.append(len(out))
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")
    xref = len(out)
    size = len(bodies) + 1
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % size).encode())
    for offset in offsets:
        out.extend(("%010d 00000 n \n" % offset).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)).encode())
    return bytes(out)


def stream(content):
    return b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content)


def put(name, data):
    with open(os.path.join(work, name), "wb") as file:
        file.write(data)


# A page of 612 by 792: a red rectangle, the text AB, a blue image of 100 by
# 100 points inside the page and another half past its left edge.
drawing = (b"1 0 0 rg 100 600 200 100 re f\n"
           b"BT /F1 24 Tf 72 500 Td (AB) Tj ET\n"
           b"q 100 0 0 100 100 100 cm /Im0 Do Q\n"
           b"q 100 0 0 100 -50 300 cm /Im0 Do Q\n")
blue = b"\x00\x00\xff" * 4
put("draw.pdf", assemble([
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 5 0 R >>"
    b" /XObject << /Im0 6 0 R >> >> /Contents 4 0 R >>",
    stream(drawing),
    b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
    b"<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceRGB"
    b" /BitsPerComponent 8 /Length %d >>\nstream\n%s\nendstream" % (len(blue), blue),
]))
put("one.pdf", assemble([
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> >>",
]))
put("two.pdf", assemble([
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Count 2 /Kids [ 3 0 R 4 0 R ] >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << >> >>",
]))
# An outline of five rows, the fourth shown closed, which the document asks to be shown.
put("outline.pdf", assemble([
    b"<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R /PageMode /UseOutlines >>",
    b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>",
    b"<< /Type /Outlines /First 5 0 R /Last 8 0 R /Count 3 >>",
    b"<< /Title (A) /Parent 4 0 R /Next 8 0 R /First 6 0 R /Last 6 0 R /Count 1 /Dest [3 0 R /Fit] >>",
    b"<< /Title (B) /Parent 5 0 R /First 7 0 R /Last 7 0 R /Count 1 /Dest [3 0 R /Fit] >>",
    b"<< /Title (C) /Parent 6 0 R /Dest [3 0 R /Fit] >>",
    b"<< /Title (D) /Parent 4 0 R /Prev 5 0 R /First 9 0 R /Last 9 0 R /Count -1 /Dest [3 0 R /Fit] >>",
    b"<< /Title (E) /Parent 8 0 R /Dest [3 0 R /Fit] >>",
]))
put("silent.pdf", b"FAKE:silent\n" + bytes(4 * 1024 * 1024))
put("silent-small.pdf", b"FAKE:silent\n")
put("tile-die.opens", b"")
put("tile-die.pdf", ("FAKE:tile-die:%s\n" % os.path.join(work, "tile-die.opens")).encode())
PY
qpdf --encrypt zq-user zq-owner 256 -- "$out/one.pdf" "$out/locked.pdf" || { echo "$name: FAIL (qpdf)"; exit 1; }

# Builds the test to start the program $2, as $1, with the sanitizer $3.
build() {
	${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
		-fsanitize="$3" -fno-sanitize-recover=all -pthread \
		-DPV_HELPER_PROGRAM="\"$2\"" \
		-I. -I"$build_root/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
		tests/pdfviewer-worker-host-test.c \
		userland/desktop/pdfviewer/worker.c \
		userland/desktop/pdfviewer/reader.c \
		userland/desktop/pdfviewer/helper-child.c \
		userland/desktop/pdfviewer/talk.c \
		userland/desktop/libbrowser/base/os-child-posix.c \
		userland/desktop/pdfhelper/protocol.c \
		-lm -o "$out/$1" || { echo "$name: FAIL (build $1)"; exit 1; }
}

build real-thread "$build_root/libexec/keiland-pdf" thread
build real-address "$build_root/libexec/keiland-pdf" address,undefined
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
	tests/pdfviewer-fake-helper.c userland/desktop/pdfhelper/protocol.c \
	-o "$out/fake-helper" || { echo "$name: FAIL (build fake-helper)"; exit 1; }
build fake-thread "$out/fake-helper" thread
build fake-address "$out/fake-helper" address,undefined

status=0
for mode in real fake; do
	for sanitizer in thread address; do
		TSAN_OPTIONS=halt_on_error=1 timeout 120 "$out/$mode-$sanitizer" "$mode" "$out" || { echo "$name: $mode-$sanitizer failed"; status=1; }
	done
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
