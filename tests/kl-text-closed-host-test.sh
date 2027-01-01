#!/bin/sh
# Builds and runs tests/kl-text-closed-host-test.c (libkeiland's text.c and
# canvas.c and libtruetype, unchanged) under ASan and UBSan, from the top of
# the tree.  Last line: PASS or FAIL.
#   sh tests/kl-text-closed-host-test.sh [BUILD_DIR]
# KL_TEXT_C names another copy of text.c (the mutation check uses it).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/kl-text-closed}
mkdir -p "$out"
d=userland/desktop
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Iapps/keiland/include -I$d/libkeiland/ui -I$d/include -I$d -I. -idirafter include/libc \
    ${KL_TEXT_C:-$d/libkeiland/ui/text.c} $d/libkeiland/ui/canvas.c \
    $d/libtruetype/face.c $d/libtruetype/cmap.c $d/libtruetype/outline.c \
    $d/libtruetype/render.c $d/libtruetype/glyph.c $d/libtruetype/design.c \
    $d/libtruetype/contour.c $d/libtruetype/color.c $d/libtruetype/companion.c $d/libtruetype/cff.c $d/libtruetype/variation.c \
    $d/libtruetype/script.c $d/libtruetype/indic.c $d/libtruetype/bidi.c $d/libtruetype/arabic.c \
    tests/kl-text-closed-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test"
