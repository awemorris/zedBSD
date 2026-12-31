#!/bin/sh
# Builds and runs tests/boot-menu-host-test.c against
# bootloader/common/boot-menu.c, boot-menu-config.c, boot-menu-edits.c,
# boot-menu-options.c, boot-menu-recovery.c, boot-menu-cli.c and
# boot-menu-env.c, with the command line's parts, the editor, the list and
# the loader's two parsers they use.
#
#   sh tests/boot-menu-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-menu.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT"
$CC $FLAGS "$ROOT/bootloader/common/boot-menu.c" "$ROOT/bootloader/common/boot-menu-config.c" \
    "$ROOT/bootloader/common/boot-menu-edits.c" "$ROOT/bootloader/common/boot-menu-options.c" \
    "$ROOT/bootloader/common/boot-menu-recovery.c" "$ROOT/bootloader/common/boot-menu-cli.c" \
    "$ROOT/bootloader/common/boot-menu-env.c" "$ROOT/bootloader/common/boot-menu-disks.c" \
    "$ROOT/bootloader/common/ok-list.c" "$ROOT/bootloader/common/ok-device.c" "$ROOT/bootloader/common/ok-forth.c" \
    "$ROOT/bootloader/common/ok-forth-run.c" "$ROOT/bootloader/common/ok-line.c" \
    "$ROOT/bootloader/common/ok-screen.c" "$ROOT/bootloader/common/start-screen.c" \
    "$ROOT/bootloader/common/boot-config-edit.c" "$ROOT/bootloader/common/boot-list.c" \
    "$ROOT/bootloader/common/ufs-read.c" "$ROOT/bootloader/uefi/zedbsd-config.c" \
    "$ROOT/bootloader/uefi/root-config.c" "$ROOT/tests/boot-menu-host-test.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 300 "$WORK/test" || { echo "test FAILED"; exit 1; }
