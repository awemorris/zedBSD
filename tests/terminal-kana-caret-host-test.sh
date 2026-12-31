#!/bin/sh
# Builds and runs tests/terminal-kana-caret-host-test.c (Terminal's block
# cursor in kana input) with Terminal's and libtruetype's sources, under
# AddressSanitizer and UndefinedBehaviorSanitizer, from the top of the tree.
# Last line: terminal-kana-caret: PASS or FAIL.
#
#   sh tests/terminal-kana-caret-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
work=${1:-build/tmp/terminal-kana-caret}
mkdir -p "$work"
U=userland/desktop
T=$U/terminal
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Wno-unused-parameter \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I$T -I. -Iapps/keiland/include -I$U/libtruetype \
	tests/terminal-kana-caret-host-test.c \
	$T/render-cpu.c $T/render-build.c $T/screen.c $T/width.c $T/marks.c $T/search.c $T/font.c $U/libkeiland/translate.c \
	$U/libtruetype/face.c $U/libtruetype/cmap.c $U/libtruetype/outline.c $U/libtruetype/render.c \
	$U/libtruetype/glyph.c $U/libtruetype/design.c $U/libtruetype/contour.c $U/libtruetype/color.c \
	$U/libtruetype/companion.c $U/libtruetype/cff.c $U/libtruetype/script.c $U/libtruetype/variation.c \
	-lm -o "$work/test" ||
	{ echo "terminal-kana-caret: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=0 timeout 120 "$work/test" || { echo "terminal-kana-caret: FAIL"; exit 1; }
