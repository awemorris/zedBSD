#!/bin/sh
# Builds and runs tests/libtruetype-marks-host-test.c (libtruetype, unchanged) under ASan and UBSan with the tree's
# Oriya and Bengali fonts, from the top of the tree: the Oriya marks are drawn back over the consonant before them, by
# the pixels and by the outlines, and the marks of a font that has them in place are not moved.
# Last line: PASS or FAIL.
#   sh tests/libtruetype-marks-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/truetype-marks}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype
f=userland/desktop/fonts
${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/face.c $d/cmap.c $d/outline.c $d/render.c $d/glyph.c $d/design.c \
    $d/contour.c $d/color.c $d/companion.c $d/cff.c $d/variation.c \
    tests/libtruetype-marks-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
if timeout 60 "$out/test" $f/noto-sans-oriya/NotoSansOriya-Regular.ttf $f/noto-sans-bengali/NotoSansBengali-Regular.ttf; then
	echo PASS
else
	echo FAIL
	exit 1
fi
