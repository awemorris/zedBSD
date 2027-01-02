#!/bin/sh
# Builds and runs tests/pdfviewer-async-host-test.c with PDF Viewer's view,
# whose documents the keiland-pdf of a Linux build (default
# build/browser-linux, or LIBPDF_BUILD) reads, and again to start
# tests/pdfviewer-fake-helper.c for a page the helper says nothing of.  Needs
# qpdf to encrypt a document.  With the argument thread it builds once, with
# the conversation in a thread of its own (helper-thread.c, serve.c) in place
# of the helper process, and runs the cases of the real helper.
#   sh tests/pdfviewer-async-host-test.sh [thread] [WORK_DIR]
# Last line: pdfviewer-async-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-async-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
threaded=0
if [ "${1:-}" = thread ]; then
	threaded=1
	shift
fi
if [ "$threaded" -eq 1 ]; then
	out="${1:-$tree/build/tmp/pdfviewer-async-thread}"
else
	out="${1:-$tree/build/tmp/pdfviewer-async}"
fi
mkdir -p "$out/include" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
cp include/libc/pdf.h "$out/include/pdf.h" || exit 1
command -v qpdf > /dev/null || { echo "$name: FAIL (no qpdf)"; exit 1; }

# The documents: three pages with a red mark in their top left corner, three
# pages of 12,000 by 9,000 points, one to encrypt, five and three pages of words, 200
# pages of long lines, 2,000 pages of a word each, three of 1,000 pages of long
# lines (ASCII, Japanese and both), one with a picture of 100 points a side, and
# two whose fake helper says nothing of its middle page or ends at the last
# page's words.
/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import os
import sys

work = sys.argv[1]


def make(name, count, width, height):
    """A document of pages of one size, each with a red square of 100 points in its top left corner."""
    content = b"1 0 0 rg 0 %d 100 100 re f" % (height - 100)
    bodies = [b"<< /Type /Catalog /Pages 2 0 R >>"]
    kids = " ".join("%d 0 R" % (3 + i) for i in range(count))
    bodies.append(("<< /Type /Pages /Count %d /Kids [ %s ] >>" % (count, kids)).encode())
    for i in range(count):
        bodies.append(("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << >> /Contents %d 0 R >>"
                       % (width, height, 3 + count)).encode())
    bodies.append(b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content))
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
    with open(os.path.join(work, name), "wb") as file:
        file.write(out)


def words(name, pages):
    """A document whose pages hold the lines given for each, in Helvetica of the size given."""
    count = len(pages)
    bodies = [b"<< /Type /Catalog /Pages 2 0 R >>"]
    kids = " ".join("%d 0 R" % (4 + i) for i in range(count))
    bodies.append(("<< /Type /Pages /Count %d /Kids [ %s ] >>" % (count, kids)).encode())
    bodies.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    for i in range(count):
        bodies.append(("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> "
                       "/Contents %d 0 R >>" % (4 + count + i)).encode())
    for size, lines in pages:
        content = b""
        for row, line in enumerate(lines):
            content += ("BT /F1 %d Tf 20 %d Td (%s) Tj ET\n" % (size, 770 - row * (size + 4), line)).encode()
        bodies.append(b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content))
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
    with open(os.path.join(work, name), "wb") as file:
        file.write(out)


def long(name, kind):
    """1,000 pages, each its number and 50 lines of 100 characters; F2's codes read as Japanese and full width."""
    count = 1000
    pairs = [(0x61, 0x3042), (0x70, 0xff50)] + [(0x30 + d, 0xff10 + d) for d in range(10)]
    cmap = ("/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CMapName /J def\n/CMapType 2 def\n"
            "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n%d beginbfchar\n" % len(pairs))
    cmap += "".join("<%02X> <%04X>\n" % pair for pair in pairs)
    cmap += "endbfchar\nendcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n"
    cmap = cmap.encode()
    bodies = [b"<< /Type /Catalog /Pages 2 0 R >>"]
    kids = " ".join("%d 0 R" % (7 + i) for i in range(count))
    bodies.append(("<< /Type /Pages /Count %d /Kids [ %s ] >>" % (count, kids)).encode())
    bodies.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    bodies.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /ToUnicode 5 0 R >>")
    bodies.append(b"<< /Length %d >>\nstream\n%s\nendstream" % (len(cmap), cmap))
    body = b""
    for row in range(50):
        font = 2 if kind == "wide" or (kind == "mixed" and row % 2) else 1
        body += ("BT /F%d 6 Tf 20 %d Td (%s) Tj ET\n" % (font, 760 - row * 10, "a" * 100)).encode()
    bodies.append(b"<< /Length %d >>\nstream\n%s\nendstream" % (len(body), body))
    for i in range(count):
        bodies.append(("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R /F2 4 0 R >> >> "
                       "/Contents [ %d 0 R 6 0 R ] >>" % (7 + count + i)).encode())
    for i in range(count):
        content = ("BT /F%d 6 Tf 20 772 Td (p%04d) Tj ET\n" % (2 if kind == "wide" else 1, i)).encode()
        bodies.append(b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content))
    out = bytearray(b"%PDF-1.7\n")
    offsets = []
    for number, text in enumerate(bodies, 1):
        offsets.append(len(out))
        out.extend(("%d 0 obj\n" % number).encode() + text + b"\nendobj\n")
    xref = len(out)
    size = len(bodies) + 1
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % size).encode())
    for offset in offsets:
        out.extend(("%010d 00000 n \n" % offset).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)).encode())
    with open(os.path.join(work, name), "wb") as file:
        file.write(out)


def picture(name):
    """A page with a green picture of 100 points a side, 50 points from its left and 92 from its top."""
    content = b"q 100 0 0 100 50 600 cm /Im1 Do Q"
    pixels = b"\x00\xff\x00" * 4
    bodies = [b"<< /Type /Catalog /Pages 2 0 R >>",
              b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>",
              b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /XObject << /Im1 5 0 R >> >> "
              b"/Contents 4 0 R >>",
              b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content),
              b"<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceRGB /BitsPerComponent 8 "
              b"/Length %d >>\nstream\n%s\nendstream" % (len(pixels), pixels)]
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
    with open(os.path.join(work, name), "wb") as file:
        file.write(out)


picture("picture.pdf")
long("long-ascii.pdf", "ascii")
long("long-wide.pdf", "wide")
long("long-mixed.pdf", "mixed")
make("three.pdf", 3, 612, 792)
make("large.pdf", 3, 12000, 9000)
words("words.pdf", [(24, ["word%d" % i] + (["same"] if i in (1, 4) else [])) for i in range(5)])
words("big.pdf", [(6, ["a" * 100] * 50 + (["zend"] if i == 199 else [])) for i in range(200)])
words("many.pdf", [(24, ["same" if i in (1, 1999) else "word"]) for i in range(2000)])
words("other.pdf", [(24, ["same"]) for i in range(3)])
with open(os.path.join(work, "textdie.opens"), "wb"):
    pass
with open(os.path.join(work, "textdie.pdf"), "wb") as file:
    file.write(("FAKE:text-die-last:%s\n" % os.path.join(work, "textdie.opens")).encode())
with open(os.path.join(work, "silent.opens"), "wb"):
    pass
with open(os.path.join(work, "silent.pdf"), "wb") as file:
    file.write(("FAKE:tile-silent:%s\n" % os.path.join(work, "silent.opens")).encode())
PY
qpdf --encrypt zq-user zq-owner 256 -- "$out/three.pdf" "$out/locked.pdf" || { echo "$name: FAIL (qpdf)"; exit 1; }

# Builds the test to start the program $2, as $1; $3 is one more option.
build() {
	helper=userland/desktop/pdfviewer/helper-child.c
	libraries=""
	if [ "$threaded" -eq 1 ]; then
		helper="userland/desktop/pdfviewer/helper-thread.c userland/desktop/pdfhelper/serve.c"
		libraries="-L$build_root/lib -lpdf -Wl,-rpath,$build_root/lib -Wl,-rpath-link,$build_root/lib"
	fi
	${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-DPV_HELPER_PROGRAM="\"$2\"" $3 -ffunction-sections -Wl,--gc-sections \
		-I. -I"$out/include" -Iapps/keiland/include -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
		tests/pdfviewer-async-host-test.c \
		userland/desktop/pdfviewer/view.c userland/desktop/pdfviewer/contents.c \
		userland/desktop/pdfviewer/find.c userland/desktop/pdfviewer/document.c \
		userland/desktop/pdfviewer/worker.c userland/desktop/pdfviewer/reader.c \
		$helper userland/desktop/pdfviewer/talk.c \
		userland/desktop/pdfhelper/protocol.c userland/desktop/libbrowser/base/os-child-posix.c \
		$libraries -lm -lpthread \
		-o "$out/$1" || { echo "$name: FAIL (build $1)"; exit 1; }
}

if [ "$threaded" -eq 1 ]; then
	build thread "$out/no-such-program" ""
	if timeout 300 "$out/thread" real "$out" "$out/thread.log"; then
		echo "$name: PASS"
		exit 0
	fi
	echo "$name: FAIL (log $out/thread.log)"
	exit 1
fi

build real "$build_root/libexec/keiland-pdf" ""
# The fake helper is built without a sanitizer, whose memory is past the helper's limit.
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
	tests/pdfviewer-fake-helper.c userland/desktop/pdfhelper/protocol.c \
	-o "$out/fake-helper" || { echo "$name: FAIL (build fake-helper)"; exit 1; }
# A helper that says nothing is given up after three seconds.
build fake "$out/fake-helper" -DPV_TALK_ASK_MS=3000

status=0
for mode in real fake; do
	timeout 300 "$out/$mode" "$mode" "$out" "$out/$mode.log" || { echo "$name: $mode failed (log $out/$mode.log)"; status=1; }
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
