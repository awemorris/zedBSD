#!/bin/sh
# Builds and runs tests/boot-text-screen-host-test.c against the loader's text
# screen (bootloader/common/text-screen.c, gallant-font.c and boot-mark.c, and
# bootloader/uefi/text-view.c with screen.c), with the canvas they draw with and
# the mark's layers (userland/desktop/artwork/mark.c) the mark's table is
# compared against.
#
#   sh tests/boot-text-screen-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  The test writes pictures of two
# screens there as PPM files.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-text-screen.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -fshort-wchar -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT -I$ROOT/bootloader/uefi"
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/boot-text-screen-host-test.c" \
    "$COMMON/text-screen.c" "$COMMON/gallant-font.c" "$COMMON/boot-mark.c" \
    "$ROOT/bootloader/uefi/text-view.c" "$ROOT/bootloader/uefi/screen.c" \
    "$COMMON/canvas.c" "$COMMON/menu-font.c" "$COMMON/menu-font-data.c" \
    "$ROOT/userland/desktop/artwork/mark.c" -lm \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 600 "$WORK/test" "$WORK" || { echo "test FAILED"; exit 1; }
