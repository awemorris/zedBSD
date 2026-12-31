#!/bin/sh
# Builds and runs tests/pdfviewer-page-host-test.c from the top of the tree.
#   sh tests/pdfviewer-page-host-test.sh [BUILD_DIR]
# Last line: pdfviewer-page-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=pdfviewer-page-host-test
out="${1:-$(pwd -P)/build/tmp/pdfviewer-page}"
mkdir -p "$out/include" || exit 1
cp include/libc/pdf.h "$out/include/pdf.h" || exit 1
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -ffunction-sections -Wl,--gc-sections \
    -I. -Iapps/keiland/include -I"$out/include" -Iuserland/desktop/pdfviewer \
    tests/pdfviewer-page-host-test.c \
    userland/desktop/pdfviewer/find.c -lm -o "$out/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }
if timeout 60 "$out/test"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
