#!/bin/sh
# Builds and runs tests/terminal-altscreen-host-test.c (terminal's main and
# alternate screens: ? 1049, ? 47, ? 1047, resizing while a program has the
# alternate screen) under AddressSanitizer and UndefinedBehaviorSanitizer,
# with gcc and with clang, from the top of the tree.
#
#   sh tests/terminal-altscreen-host-test.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/terminal-altscreen and is reused.  The last
# line is `terminal-altscreen: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-altscreen}
mkdir -p "$work"

d=userland/desktop
status=0
for compiler in gcc clang
do
	"$compiler" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I$d/terminal -I. -Iapps/keiland/include -I$d/libtruetype \
		tests/terminal-altscreen-host-test.c \
		$d/terminal/screen.c $d/terminal/width.c $d/terminal/marks.c \
		-o "$work/test-$compiler" || { echo "build ($compiler): FAIL"; status=1; continue; }
	timeout 300 "$work/test-$compiler" || status=1
done

if [ "$status" -ne 0 ]; then
	echo "terminal-altscreen: FAIL"
	exit 1
fi
echo "terminal-altscreen: PASS"
