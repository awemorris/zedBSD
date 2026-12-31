#!/bin/sh
# Builds and runs tests/boot-menu-draw-host-test.c against
# bootloader/common/boot-menu-draw.c, with the canvas and the fonts it draws
# with.  The file under test is compiled with its text drawing replaced by the
# test's recorder, and the test gives it its own menu in place of boot-menu.c.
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
$CC $FLAGS -Dzbl_text_draw=test_text_draw -c "$ROOT/bootloader/common/boot-menu-draw.c" \
    -o "$WORK/boot-menu-draw.o" || { echo "BUILD FAILED"; exit 1; }
$CC $FLAGS "$WORK/boot-menu-draw.o" \
    "$ROOT/bootloader/common/canvas.c" "$ROOT/bootloader/common/menu-font.c" \
    "$ROOT/bootloader/common/menu-font-data.c" "$ROOT/tests/boot-menu-draw-host-test.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
if [ $# -ge 1 ]; then
	mkdir -p "$1"
fi
timeout 600 "$WORK/test" "$@" || { echo "test FAILED"; exit 1; }
