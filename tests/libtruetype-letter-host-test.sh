#!/bin/sh
# Builds and runs tests/libtruetype-letter-host-test.c (libtruetype, unchanged) under ASan and UBSan with the tree's
# fonts, from the top of the tree: the Latin, Greek and Cyrillic letters the desktop's font has only from its
# monospaced companion are named for the font of those letters, and no others are.
# Last line: PASS or FAIL.
#   sh tests/libtruetype-letter-host-test.sh [BUILD_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/truetype-letter}
mkdir -p "$out/inc"
ln -sfn "$PWD/include/libc/truetype" "$out/inc/truetype"
d=userland/desktop/libtruetype
f=userland/desktop/fonts
${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$out/inc" -I. -I$d \
    $d/face.c $d/cmap.c $d/outline.c $d/render.c $d/glyph.c $d/design.c \
    $d/contour.c $d/color.c $d/companion.c $d/cff.c $d/variation.c \
    tests/libtruetype-letter-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" $f/mahora/Mahora-Regular.ttf $f/mahora/Mahora-Mono.ttf $f/jetbrains-mono/JetBrainsMono-Regular.ttf
