#!/bin/sh
# Builds and runs tests/notes-toolbar-fit-host-test.c (Notes' ui.c with
# libkeiland's text, canvas and theme and libtruetype, unchanged) under ASan
# and UBSan, from the top of the tree.  Last line: PASS or FAIL.
#   sh tests/notes-toolbar-fit-host-test.sh [BUILD_DIR]
# NOTES_UI_C names another copy of ui.c (to check that the test can fail).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
out=${1:-build/tmp/notes-toolbar-fit}
mkdir -p "$out/fonts" || { echo "FAIL (build)"; exit 1; }
d=userland/desktop
cp $d/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf "$out/fonts/keiland-fallback.ttf" || { echo "FAIL (fonts)"; exit 1; }
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DKEILAND_DATADIR="\"$out\"" \
    -I$d/notes -I$d/libkeiland/ui -I$d/include -I$d -I. -Iapps/keiland/include -idirafter include/libc \
    ${NOTES_UI_C:-$d/notes/ui.c} $d/libkeiland/ui/text.c $d/libkeiland/ui/canvas.c $d/libkeiland/ui/theme.c \
    $d/libkeiland/translate.c $d/libtruetype/*.c \
    tests/notes-toolbar-fit-host-test.c -lm -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
timeout 60 "$out/test" $d/fonts/mahora/Mahora-Regular.ttf
