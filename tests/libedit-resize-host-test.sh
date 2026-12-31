#!/bin/sh
# Builds and runs tests/libedit-resize-host-test.c (the line editor on
# terminal's grid while the grid's width changes) under AddressSanitizer and
# UndefinedBehaviorSanitizer, with gcc and with clang.
#
#   sh tests/libedit-resize-host-test.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/libedit-resize.  The last line is
# `libedit-resize: PASS` or FAIL; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/libedit-resize}
mkdir -p "$work" || exit 2

d=userland/desktop
sources="tests/libedit-resize-host-test.c $d/terminal/screen.c $d/terminal/width.c $d/terminal/marks.c"
includes="-I$d/terminal -Iuserland/base/libedit -I. -Iapps/keiland/include -I$d/libtruetype"
status=0
for compiler in gcc clang
do
	timeout 300 "$compiler" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		$includes $sources -o "$work/test-$compiler" || exit 2
	ASAN_OPTIONS=detect_leaks=0 timeout 120 "$work/test-$compiler" || status=1
done

if [ "$status" -ne 0 ]; then
	echo "libedit-resize: FAIL"
	exit 1
fi
echo "libedit-resize: PASS"
