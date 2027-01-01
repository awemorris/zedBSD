#!/bin/sh
# Builds and runs tests/pdfviewer-turn-host-test.c with PDF Viewer's document,
# worker and reader, which start the keiland-pdf of a Linux build (default
# build/browser-linux, or LIBPDF_BUILD).
#   sh tests/pdfviewer-turn-host-test.sh [WORK_DIR]
# Last line: pdfviewer-turn-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-turn-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
out="${1:-$tree/build/tmp/pdfviewer-turn}"
mkdir -p "$out" || exit 1

/usr/bin/python3 -I - "$out/turn.pdf" <<'PY' || { echo "$name: FAIL (pdf)"; exit 1; }
import sys

out = bytearray(b"%PDF-1.7\n")
offsets = {}


def add(number, body):
    offsets[number] = len(out)
    out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")


content = b"1 0 0 rg 0 90 20 10 re f 0 0 0 rg BT /F1 12 Tf 50 40 Td (AB) Tj ET"
add(1, b"<< /Type /Catalog /Pages 2 0 R >>")
add(2, b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>")
add(3, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>")
add(4, b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
add(5, b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content))
xref = len(out)
out.extend(b"xref\n0 6\n0000000000 65535 f \n")
for number in range(1, 6):
    out.extend(("%010d 00000 n \n" % offsets[number]).encode())
out.extend(("trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % xref).encode())
with open(sys.argv[1], "wb") as file:
    file.write(out)
PY

${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread \
	-DPV_HELPER_PROGRAM="\"$build_root/libexec/keiland-pdf\"" \
	-I. -I"$build_root/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
	tests/pdfviewer-turn-host-test.c \
	userland/desktop/pdfviewer/document.c \
	userland/desktop/pdfviewer/worker.c userland/desktop/pdfviewer/reader.c \
	userland/desktop/pdfviewer/helper-child.c userland/desktop/pdfviewer/talk.c \
	userland/desktop/pdfhelper/protocol.c userland/desktop/libbrowser/base/os-child-posix.c \
	-lm -lpthread \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/turn.pdf"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
