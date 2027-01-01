#!/bin/sh
# Builds and runs tests/pdfviewer-contents-host-test.c with PDF Viewer's
# contents, document, worker and reader, which start the keiland-pdf of a Linux
# build (default build/browser-linux, or LIBPDF_BUILD).
#   sh tests/pdfviewer-contents-host-test.sh [WORK_DIR]
# Last line: pdfviewer-contents-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-contents-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
out="${1:-$tree/build/tmp/pdfviewer-contents}"
mkdir -p "$out" || exit 1

/usr/bin/python3 -I - "$out/outline.pdf" <<'PY' || { echo "$name: FAIL (pdf)"; exit 1; }
import sys

out = bytearray(b"%PDF-1.7\n")
offsets = {}


def add(number, body):
    offsets[number] = len(out)
    out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")


add(1, b"<< /Type /Catalog /Pages 2 0 R /Outlines 4 0 R /PageMode /UseOutlines >>")
add(2, b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>")
add(3, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] >>")
add(4, b"<< /Type /Outlines /First 5 0 R /Last 8 0 R /Count 3 >>")
add(5, b"<< /Title (A) /Parent 4 0 R /Next 8 0 R /First 6 0 R /Last 6 0 R /Count 1 /Dest [3 0 R /Fit] >>")
add(6, b"<< /Title (B) /Parent 5 0 R /First 7 0 R /Last 7 0 R /Count 1 /Dest [3 0 R /Fit] >>")
add(7, b"<< /Title (C) /Parent 6 0 R /Dest [3 0 R /Fit] >>")
add(8, b"<< /Title (D) /Parent 4 0 R /Prev 5 0 R /First 9 0 R /Last 9 0 R /Count -1 /Dest [3 0 R /Fit] >>")
add(9, b"<< /Title (E) /Parent 8 0 R /Dest [3 0 R /Fit] >>")
xref = len(out)
out.extend(b"xref\n0 10\n0000000000 65535 f \n")
for number in range(1, 10):
    out.extend(("%010d 00000 n \n" % offsets[number]).encode())
out.extend(("trailer\n<< /Size 10 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % xref).encode())
with open(sys.argv[1], "wb") as file:
    file.write(out)
PY

${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread \
	-DPV_HELPER_PROGRAM="\"$build_root/libexec/keiland-pdf\"" -ffunction-sections -Wl,--gc-sections \
	-I. -I"$build_root/include" -Iapps/keiland/include -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
	tests/pdfviewer-contents-host-test.c userland/desktop/pdfviewer/contents.c \
	userland/desktop/pdfviewer/document.c \
	userland/desktop/pdfviewer/worker.c userland/desktop/pdfviewer/reader.c \
	userland/desktop/pdfviewer/helper-child.c userland/desktop/pdfviewer/talk.c \
	userland/desktop/pdfhelper/protocol.c userland/desktop/libbrowser/base/os-child-posix.c \
	-lm -lpthread \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/outline.pdf"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
