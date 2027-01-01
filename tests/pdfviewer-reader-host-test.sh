#!/bin/sh
# Builds PDF Viewer's opening of a document in its helper (reader.c, talk.c,
# helper-child.c) and tests/pdfviewer-reader-host-test.c with the sanitizers
# on the Linux host, three times: to start the real keiland-pdf, a file that
# is not there and tests/pdfviewer-fake-helper.c (built without the
# sanitizers, whose memory is past the helper's limit).  Needs qpdf to
# encrypt a document.
# Last line: pdfviewer-reader-host-test: PASS or FAIL.
#   sh tests/pdfviewer-reader-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux browser build directory (default build/browser-linux),
# built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-reader-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/pdfviewer-reader"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
build_root="$(cd "$build_root" && pwd -P)" || { echo "$name: FAIL (no build directory)"; exit 1; }
command -v qpdf > /dev/null || { echo "$name: FAIL (no qpdf)"; exit 1; }

# The unreadable document an earlier run left is made writable again.
if [ -f "$out/unreadable.pdf" ]; then
	chmod 600 "$out/unreadable.pdf" || { echo "$name: FAIL (chmod)"; exit 1; }
fi

# The documents: one page as it is, the same padded to 20 MiB with comments,
# three pages with their sizes and text, and the ones whose first line tells
# the fake helper what to do (with an empty log of its helpers for some).
/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import os
import sys

work = sys.argv[1]


def assemble(bodies, padding):
    """The objects in order, with padding bytes of comment lines before the table."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = []
    for number, body in enumerate(bodies, 1):
        offsets.append(len(out))
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")
    out.extend((b"%" + b"x" * 1022 + b"\n") * (padding // 1024))
    xref = len(out)
    size = len(bodies) + 1
    out.extend(("xref\n0 %d\n0000000000 65535 f \n" % size).encode())
    for offset in offsets:
        out.extend(("%010d 00000 n \n" % offset).encode())
    out.extend(("trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref)).encode())
    return bytes(out)


def stream(content):
    return b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content)


def make_pdf(padding):
    """One page."""
    return assemble([
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> /Contents 4 0 R >>",
        stream(b"1 0 0 rg 0 90 20 10 re f"),
    ], padding)


def make_three():
    """Three pages: a plain one, one that draws AB, and one whose MediaBox cannot be read."""
    return assemble([
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Count 3 /Kids [ 3 0 R 4 0 R 5 0 R ] >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 7 0 R >> >> /Contents 6 0 R >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200] /Resources << >> >>",
        stream(b"BT /F1 24 Tf 72 700 Td (AB) Tj ET"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
    ], 0)


def put(name, data):
    with open(os.path.join(work, name), "wb") as file:
        file.write(data)


put("one.pdf", make_pdf(0))
put("large.pdf", make_pdf(20 * 1024 * 1024))
put("text.pdf", b"This is a note, not a document.\n" * 4)
put("empty.pdf", b"")
put("unreadable.pdf", make_pdf(0))
put("three.pdf", make_three())
for case in ("text-die", "text-silent", "text-bad", "die-once", "pages-change"):
    log = os.path.join(work, case + ".opens")
    put(case + ".opens", b"")
    put(case + ".pdf", ("FAKE:%s:%s\n" % (case, log)).encode())
# One more that ends its first helper, for the test to rewrite while it is open.
log = os.path.join(work, "rewritten.opens")
put("rewritten.opens", b"")
put("rewritten.pdf", ("FAKE:die-once:%s\n" % log).encode())
for case in ("early-nomem", "early-ok", "die", "pages-max", "no-pages", "silent"):
    line = ("FAKE:%s\n" % case).encode()
    put(case + ".pdf", line + bytes(4 * 1024 * 1024))
put("silent-small.pdf", b"FAKE:silent\n")
PY
qpdf --encrypt zq-user zq-owner 256 -- "$out/one.pdf" "$out/locked.pdf" || { echo "$name: FAIL (qpdf)"; exit 1; }
truncate -s 257M "$out/huge.pdf" || { echo "$name: FAIL (truncate)"; exit 1; }
chmod 000 "$out/unreadable.pdf" || { echo "$name: FAIL (chmod)"; exit 1; }
mkdir -p "$out/directory.pdf" || { echo "$name: FAIL (mkdir)"; exit 1; }
[ -p "$out/fifo.pdf" ] || mkfifo "$out/fifo.pdf" || { echo "$name: FAIL (mkfifo)"; exit 1; }

# Builds the test to start the program $2, as $1, with the further flags $3.
# The test itself also reads a document with libpdf, to compare.
build() {
	${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
		-fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
		-DPV_HELPER_PROGRAM="\"$2\"" ${3:-} \
		-I. -I"$build_root/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
		tests/pdfviewer-reader-host-test.c \
		userland/desktop/pdfviewer/reader.c \
		userland/desktop/pdfviewer/helper-child.c \
		userland/desktop/pdfviewer/talk.c \
		userland/desktop/libbrowser/base/os-child-posix.c \
		userland/desktop/pdfhelper/protocol.c \
		-L"$build_root/lib" -lpdf -lm \
		-Wl,-rpath,"$build_root/lib" -Wl,-rpath-link,"$build_root/lib" \
		-o "$out/$1" || { echo "$name: FAIL (build $1)"; exit 1; }
}

build real "$build_root/libexec/keiland-pdf"
build missing "$out/no-such-program"
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
	tests/pdfviewer-fake-helper.c userland/desktop/pdfhelper/protocol.c \
	-o "$out/fake-helper" || { echo "$name: FAIL (build fake-helper)"; exit 1; }
# The helper that says nothing is given up on sooner than a real one would be.
build fake "$out/fake-helper" -DPV_TALK_ASK_MS=300U

status=0
for mode in real missing fake; do
	timeout 120 "$out/$mode" "$mode" "$out" || { echo "$name: $mode failed"; status=1; }
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
