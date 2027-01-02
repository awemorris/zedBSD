#!/bin/sh
# Builds and runs tests/kl-text-indic-host-test.c (libkeiland's text.c and
# canvas.c and libtruetype, unchanged) under ASan and UBSan with the tree's
# fonts, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/kl-text-indic-host-test.sh [BUILD_DIR]
# KL_TEXT_C names another copy of text.c (to check that the test can fail).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/kl-text-indic}
mkdir -p "$out/fonts" || { echo "FAIL (build)"; exit 1; }
d=userland/desktop
f=$d/fonts
cp $f/mahora/Mahora-Regular.ttf "$out/fonts/keiland.ttf" &&
cp $f/droid-sans-fallback/DroidSansFallbackFull.ttf "$out/fonts/keiland-fallback.ttf" &&
cp $f/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf "$out/fonts/keiland-devanagari.ttf" &&
cp $f/noto-sans-bengali/NotoSansBengali-Regular.ttf "$out/fonts/keiland-bengali.ttf" &&
cp $f/noto-sans-tamil/NotoSansTamil-Regular.ttf "$out/fonts/keiland-tamil.ttf" &&
cp $f/noto-sans-sinhala/NotoSansSinhala-Regular.ttf "$out/fonts/keiland-sinhala.ttf" &&
cp $f/noto-sans-thai/NotoSansThai-Regular.ttf "$out/fonts/keiland-thai.ttf" &&
cp $f/noto-sans-lao/NotoSansLao-Regular.ttf "$out/fonts/keiland-lao.ttf" ||
	{ echo "FAIL (fonts)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DKEILAND_DATADIR="\"$out\"" \
    -I$d/libkeiland/ui -I$d/include -I$d -I. -idirafter include/libc \
    ${KL_TEXT_C:-$d/libkeiland/ui/text.c} $d/libkeiland/ui/canvas.c \
    $d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c \
    $d/libtruetype/render.c $d/libtruetype/glyph.c $d/libtruetype/design.c \
    $d/libtruetype/contour.c $d/libtruetype/color.c $d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/variation.c \
    $d/libtruetype/script.c $d/libtruetype/indic.c $d/libtruetype/bidi.c $d/libtruetype/arabic.c \
    tests/kl-text-indic-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
