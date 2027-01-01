#!/bin/sh
# Builds and runs tests/libtruetype-bidi-host-test.c (the order of a line with
# right-to-left text, and the forms of Arabic letters) under ASan and UBSan,
# from the top of the tree.  Last line: libtruetype-bidi: PASS or FAIL.
#   sh tests/libtruetype-bidi-host-test.sh [WORKDIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/libtruetype-bidi}
mkdir -p "$work" || exit 1
d=userland/desktop
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I$d/libbrowser -I$d/include -I$d -I. -Iinclude -idirafter include/libc \
	tests/libtruetype-bidi-host-test.c $d/libtruetype/bidi.c $d/libtruetype/arabic.c \
	$d/libbrowser/text/arabic.c $d/libbrowser/text/arabic-table.c -o "$work/test" ||
	{ echo "libtruetype-bidi: FAIL (build)"; exit 1; }
timeout 60 "$work/test" || { echo "libtruetype-bidi: FAIL"; exit 1; }
echo "libtruetype-bidi: PASS"
