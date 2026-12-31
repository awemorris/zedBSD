#!/bin/sh
# Builds and runs tests/uefi-boot-entries-host-test.c: the UEFI loader's
# reading of the firmware's other boot entries and its write of BootNext,
# against a fake firmware with a variable table.
#
#   sh tests/uefi-boot-entries-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# The last line is PASS when every check held.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-boot-entries.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=gnu11 -fshort-wchar -fno-builtin -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi"
LOADER=$ROOT/bootloader/uefi
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/uefi-boot-entries-host-test.c" \
    "$LOADER/boot-entries.c" "$LOADER/partitions.c" "$LOADER/volume-discovery.c" \
    "$COMMON/ufs-read.c" "$COMMON/boot-list.c" "$COMMON/boot-choice.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 120 "$WORK/test" || { echo "FAIL"; exit 1; }
