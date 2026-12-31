#!/bin/sh
# Builds and runs tests/uefi-menu-firmware-host-test.c against the boot menu's
# firmware side (bootloader/uefi/menu-keys.c, menu-files.c, menu-firmware.c,
# menu-save.c).
#
#   sh tests/uefi-menu-firmware-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# The last line is PASS when every check held.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-menu-firmware.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fshort-wchar -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi"
$CC $FLAGS "$ROOT/bootloader/uefi/menu-keys.c" "$ROOT/bootloader/uefi/menu-files.c" \
    "$ROOT/bootloader/uefi/menu-firmware.c" "$ROOT/bootloader/uefi/boot-keys.c" \
    "$ROOT/bootloader/uefi/menu-save.c" "$ROOT/bootloader/uefi/zedbsd-config.c" \
    "$ROOT/bootloader/uefi/root-config.c" "$ROOT/bootloader/common/boot-config-edit.c" \
    "$ROOT/bootloader/common/boot-choice.c" \
    "$ROOT/bootloader/common/boot-list.c" "$ROOT/bootloader/common/ufs-read.c" \
    "$ROOT/tests/uefi-menu-firmware-host-test.c" -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 60 "$WORK/test" || { echo "FAIL"; exit 1; }
