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
# and the ones whose first line tells the fake helper what to do.
/usr/bin/python3 -I - "$out" <<'PY' || { echo "$name: FAIL (documents)"; exit 1; }
import os
import sys

work = sys.argv[1]


def make_pdf(padding):
    """One page, with padding bytes of comment lines before the table."""
    out = bytearray(b"%PDF-1.7\n")
    offsets = {}

    def add(number, body):
        offsets[number] = len(out)
        out.extend(("%d 0 obj\n" % number).encode() + body + b"\nendobj\n")

    content = b"1 0 0 rg 0 90 20 10 re f"
    add(1, b"<< /Type /Catalog /Pages 2 0 R >>")
    add(2, b"<< /Type /Pages /Count 1 /Kids [ 3 0 R ] >>")
    add(3, b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 100] /Resources << >> /Contents 4 0 R >>")
    add(4, b"<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content))
    out.extend((b"%" + b"x" * 1022 + b"\n") * (padding // 1024))
    xref = len(out)
    out.extend(b"xref\n0 5\n0000000000 65535 f \n")
    for number in range(1, 5):
        out.extend(("%010d 00000 n \n" % offsets[number]).encode())
    out.extend(("trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % xref).encode())
    return bytes(out)


def put(name, data):
    with open(os.path.join(work, name), "wb") as file:
        file.write(data)


put("one.pdf", make_pdf(0))
put("large.pdf", make_pdf(20 * 1024 * 1024))
put("text.pdf", b"This is a note, not a document.\n" * 4)
put("empty.pdf", b"")
put("unreadable.pdf", make_pdf(0))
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

# Builds the test to start the program $2, as $1.
build() {
	${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
		-fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
		-DPV_HELPER_PROGRAM="\"$2\"" \
		-I. -I"$build_root/include" -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
		tests/pdfviewer-reader-host-test.c \
		userland/desktop/pdfviewer/reader.c \
		userland/desktop/pdfviewer/helper-child.c \
		userland/desktop/pdfviewer/talk.c \
		userland/desktop/libbrowser/base/os-child-posix.c \
		userland/desktop/pdfhelper/protocol.c \
		-o "$out/$1" || { echo "$name: FAIL (build $1)"; exit 1; }
}

build real "$build_root/libexec/keiland-pdf"
build missing "$out/no-such-program"
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
	tests/pdfviewer-fake-helper.c userland/desktop/pdfhelper/protocol.c \
	-o "$out/fake-helper" || { echo "$name: FAIL (build fake-helper)"; exit 1; }
build fake "$out/fake-helper"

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
