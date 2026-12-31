#!/bin/sh
# Builds and runs tests/text-draw-host-test.c against the drawing of the
# text cells (src/drivers/generic/text-draw.c and its two font tables), with
# the loader's text screen (bootloader/common/text-screen.c) to compare the
# grid and the pixels against.
#
#   sh tests/text-draw-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  The test writes pictures of two
# screens there as PPM files.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/text-draw.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/src"
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/text-draw-host-test.c" \
    "$ROOT/src/drivers/generic/text-draw.c" \
    "$ROOT/src/drivers/platform/pcat/graphics/vgafont.c" \
    "$COMMON/gallant-font.c" "$COMMON/text-screen.c" "$COMMON/boot-mark.c" \
    "$COMMON/canvas.c" "$COMMON/menu-font.c" "$COMMON/menu-font-data.c" \
    -lm -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 900 "$WORK/test" "$WORK" || { echo "test FAILED"; exit 1; }
