#!/bin/sh
# Builds and runs tests/terminal-marks-host-test.c (terminal's grid, search, glyph atlas and frame builder, and
# libtruetype, unchanged) under AddressSanitizer and UndefinedBehaviorSanitizer, with gcc and with clang.
#
#   sh tests/terminal-marks-host-test.sh [WORKDIR]
#
# SOURCES_DIR names another copy of the terminal's sources (the mutation check uses it).  WORKDIR defaults to
# build/tmp/terminal-marks and is reused.  The last line is `terminal-marks: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-marks}
src=${SOURCES_DIR:-userland/desktop/terminal}
mkdir -p "$work/fonts"

# The script fonts under the names they are installed with.
f=$(pwd)/userland/desktop/fonts
for pair in hebrew:noto-sans-hebrew/NotoSansHebrew-Regular thai:noto-sans-thai/NotoSansThai-Regular \
	hangul:gothic-a1/GothicA1-Regular symbols2:noto-sans-symbols2/NotoSansSymbols2-Regular \
	symbols:noto-sans-symbols/NotoSansSymbols-Regular math:noto-sans-math/NotoSansMath-Regular \
	latin:noto-sans/NotoSans-Regular
do
	name=$work/fonts/keiland-${pair%%:*}.ttf
	[ -e "$name" ] || ln -s "$f/${pair#*:}.ttf" "$name"
done

d=userland/desktop
library="$d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c $d/libtruetype/render.c
	$d/libtruetype/glyph.c $d/libtruetype/design.c $d/libtruetype/contour.c $d/libtruetype/color.c
	$d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/script.c $d/libtruetype/variation.c"
status=0
for compiler in gcc clang
do
	"$compiler" -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
		-fsanitize=address,undefined -fno-sanitize-recover=all \
		-I"$src" -I. -Iapps/keiland/include -I$d/libtruetype \
		tests/terminal-marks-host-test.c \
		"$src/screen.c" "$src/width.c" "$src/marks.c" "$src/search.c" "$src/font.c" "$src/render-build.c" userland/desktop/libkeiland/translate.c \
		$library -lm -o "$work/test-$compiler" || { echo "build ($compiler): FAIL"; status=1; continue; }
	timeout 300 "$work/test-$compiler" "$work/fonts" || status=1
done

if [ "$status" -ne 0 ]; then
	echo "terminal-marks: FAIL"
	exit 1
fi
echo "terminal-marks: PASS"
