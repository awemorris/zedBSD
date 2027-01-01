#!/bin/sh
# Builds and runs tests/kl-text-latin-host-test.c (libkeiland's text.c and canvas.c and libtruetype, unchanged) under
# ASan and UBSan with the tree's fonts, from the top of the tree: with the font of the Latin, Greek and Cyrillic
# letters installed, without it, and with the monospaced font as the main one.  Last line: PASS or FAIL.
#   sh tests/kl-text-latin-host-test.sh [BUILD_DIR]
# KL_TEXT_C names another copy of text.c (to check that the test can fail).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/kl-text-latin}
d=userland/desktop
f=$d/fonts
failed=0

# run NAME MAIN WIDTH: builds the test for the fonts of NAME, and runs it.
run() {
	${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
	    -fsanitize=address,undefined -fno-sanitize-recover=all \
	    -DKEILAND_DATADIR="\"$out/$1\"" \
	    -I$d/libkeiland/ui -I$d/include -I$d -I. -idirafter include/libc \
	    ${KL_TEXT_C:-$d/libkeiland/ui/text.c} $d/libkeiland/ui/canvas.c \
	    $d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c \
	    $d/libtruetype/render.c $d/libtruetype/glyph.c $d/libtruetype/design.c \
	    $d/libtruetype/contour.c $d/libtruetype/color.c $d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/variation.c \
	    $d/libtruetype/script.c $d/libtruetype/indic.c $d/libtruetype/bidi.c $d/libtruetype/arabic.c \
	    tests/kl-text-latin-host-test.c -lm -o "$out/$1/test" ||
		{ echo "FAIL (build)"; exit 1; }
	timeout 60 "$out/$1/test" "$2" "$3" || { echo "in $1"; failed=1; }
}

# The desktop's fonts, and the same without the font of the letters.
mkdir -p "$out/all/fonts" "$out/few/fonts" || { echo "FAIL (build)"; exit 1; }
for set in all few; do
	cp $f/jetbrains-mono/JetBrainsMono-Regular.ttf "$out/$set/fonts/keiland-fallback-mono.ttf" ||
		{ echo "FAIL (fonts)"; exit 1; }
done
cp $f/noto-sans/NotoSans-Regular.ttf "$out/all/fonts/keiland-latin.ttf" || { echo "FAIL (fonts)"; exit 1; }

run all $f/mahora/Mahora-Regular.ttf 26
run few $f/mahora/Mahora-Regular.ttf 60
run all $f/mahora/Mahora-Mono.ttf 60

# The answer.
if [ $failed -ne 0 ]; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
