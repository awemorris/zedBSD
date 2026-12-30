#!/bin/sh
# Builds and runs tests/boot-menu-draw-host-test.c against
# bootloader/common/boot-menu-draw.c and boot-menu-hint.c, with the canvas and
# the fonts they draw with.  The two files under test are compiled with their
# text drawing replaced by the test's recorder, and the test gives them its own
# menu in place of boot-menu.c.
#
#   sh tests/boot-menu-draw-host-test.sh [PICTUREDIR]
#
# With a PICTUREDIR the test also writes pictures of the screens there as PPM
# files.  Nothing is removed: a new work directory is made under build/tmp each
# run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=$(mktemp -d "$ROOT/build/tmp/boot-menu-draw.XXXXXX")
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT"
for name in boot-menu-draw boot-menu-hint; do
	$CC $FLAGS -Dzbl_text_draw=test_text_draw -c "$ROOT/bootloader/common/$name.c" \
	    -o "$WORK/$name.o" || { echo "BUILD FAILED"; exit 1; }
done
$CC $FLAGS "$WORK/boot-menu-draw.o" "$WORK/boot-menu-hint.o" \
    "$ROOT/bootloader/common/canvas.c" "$ROOT/bootloader/common/menu-font.c" \
    "$ROOT/bootloader/common/menu-font-data.c" "$ROOT/tests/boot-menu-draw-host-test.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
if [ $# -ge 1 ]; then
	mkdir -p "$1"
fi
timeout 600 "$WORK/test" "$@" || { echo "test FAILED"; exit 1; }
