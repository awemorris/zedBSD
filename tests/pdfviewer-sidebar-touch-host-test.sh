#!/bin/sh
# Builds and runs tests/pdfviewer-sidebar-touch-host-test.c with PDF Viewer's
# view, whose documents the keiland-pdf of a Linux build (default
# build/browser-linux, or LIBPDF_BUILD) reads.
#   sh tests/pdfviewer-sidebar-touch-host-test.sh [WORK_DIR]
# Last line: pdfviewer-sidebar-touch-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-sidebar-touch-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
out="${1:-$tree/build/tmp/pdfviewer-sidebar-touch}"
mkdir -p "$out/include" || exit 1
cp include/libc/pdf.h "$out/include/pdf.h" || exit 1

/usr/bin/python3 -I - "$out/long.pdf" 40 "$out/short.pdf" 2 <<'PY' || { echo "$name: FAIL (pdf)"; exit 1; }
import sys


def make(path, count):
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}

    def add(number, body):
        offsets[number] = len(out)
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")

    # The catalog, the pages (tall ones), and an outline row for each page.
    first_page = 4
    first_row = first_page + count
    add(1, b"<< /Type /Catalog /Pages 2 0 R /Outlines 3 0 R >>")
    kids = " ".join("%d 0 R" % (first_page + i) for i in range(count))
    add(2, ("<< /Type /Pages /Count %d /Kids [ %s ] >>" % (count, kids)).encode())
    add(3, ("<< /Type /Outlines /First %d 0 R /Last %d 0 R /Count %d >>" % (first_row, first_row + count - 1, count)).encode())
    for i in range(count):
        add(first_page + i, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 1000] >>")
    for i in range(count):
        body = "/Title (Page %d) /Parent 3 0 R /Dest [%d 0 R /Fit]" % (i + 1, first_page + i)
        if i > 0:
            body += " /Prev %d 0 R" % (first_row + i - 1)
        if i + 1 < count:
            body += " /Next %d 0 R" % (first_row + i + 1)
        add(first_row + i, ("<< " + body + " >>").encode())
    size = first_row + count
    xref = len(out)
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % size).encode())
    for number in range(1, size):
        out.extend(("%010d 00000 n \n" % offsets[number]).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)).encode())
    with open(path, "wb") as file:
        file.write(out)


make(sys.argv[1], int(sys.argv[2]))
make(sys.argv[3], int(sys.argv[4]))
PY

${CC:-clang} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -pthread \
	-DPV_HELPER_PROGRAM="\"$build_root/libexec/keiland-pdf\"" -ffunction-sections -Wl,--gc-sections \
	-I. -I"$out/include" -Iapps/keiland/include -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
	tests/pdfviewer-sidebar-touch-host-test.c \
	userland/desktop/pdfviewer/touch.c userland/desktop/pdfviewer/touch-sidebar.c \
	userland/desktop/pdfviewer/view.c userland/desktop/pdfviewer/contents.c \
	userland/desktop/pdfviewer/find.c \
	userland/desktop/pdfviewer/document.c \
	userland/desktop/pdfviewer/worker.c userland/desktop/pdfviewer/reader.c \
	userland/desktop/pdfviewer/helper-child.c userland/desktop/pdfviewer/talk.c \
	userland/desktop/pdfhelper/protocol.c userland/desktop/libbrowser/base/os-child-posix.c \
	userland/desktop/libkeiland/scroll.c userland/desktop/libkeiland/scroll-pad.c \
	userland/desktop/libkeiland/gesture.c userland/desktop/libkeiland/motion.c \
	-lm -lpthread \
	-o "$out/test" || { echo "$name: FAIL (build)"; exit 1; }
if timeout 60 "$out/test" "$out/long.pdf" "$out/short.pdf" "$out/log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
