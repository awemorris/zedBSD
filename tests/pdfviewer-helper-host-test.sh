#!/bin/sh
# Builds PDF Viewer's starting and ending of its helper (helper-child.c), its
# one question to it (talk.c) and tests/pdfviewer-helper-host-test.c with the
# sanitizers on the Linux host, four times: to start the real keiland-pdf, a
# file that is not there, /bin/false and tests/pdfviewer-fake-helper.c (built
# without the sanitizers, whose memory is past the helper's limit).
# Last line: pdfviewer-helper-host-test: PASS or FAIL.
#   sh tests/pdfviewer-helper-host-test.sh [WORK_DIR]
# LIBPDF_BUILD is a Linux browser build directory (default build/browser-linux),
# built beforehand.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
tree="$(pwd -P)"
name=pdfviewer-helper-host-test
build_root="${LIBPDF_BUILD:-$tree/build/browser-linux}"
if [ $# -ge 1 ]; then
	out="$1"
else
	out="$tree/build/tmp/pdfviewer-helper"
fi
mkdir -p "$out" || { echo "$name: FAIL (mkdir)"; exit 1; }
out="$(cd "$out" && pwd -P)"
build_root="$(cd "$build_root" && pwd -P)" || { echo "$name: FAIL (no build directory)"; exit 1; }

# Builds the test to start the program $2, as $1.
build() {
	${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE \
		-fsanitize=address,undefined -fno-sanitize-recover=all -pthread \
		-DPV_HELPER_PROGRAM="\"$2\"" \
		-I. -Iuserland/desktop/libbrowser -Iuserland/desktop/pdfviewer \
		tests/pdfviewer-helper-host-test.c \
		userland/desktop/pdfviewer/helper-child.c \
		userland/desktop/pdfviewer/talk.c \
		userland/desktop/libbrowser/base/os-child-posix.c \
		userland/desktop/pdfhelper/protocol.c \
		-o "$out/$1" || { echo "$name: FAIL (build $1)"; exit 1; }
}

build real "$build_root/libexec/keiland-pdf"
build missing "$out/no-such-program"
build false /bin/false
${CC:-clang} -std=gnu11 -O1 -g -Wall -Wextra -Werror -D_GNU_SOURCE -I. \
	tests/pdfviewer-fake-helper.c userland/desktop/pdfhelper/protocol.c \
	-o "$out/fake-helper" || { echo "$name: FAIL (build fake-helper)"; exit 1; }
build talk "$out/fake-helper"

status=0
for mode in real missing false talk; do
	timeout 120 "$out/$mode" "$mode" || { echo "$name: $mode failed"; status=1; }
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
