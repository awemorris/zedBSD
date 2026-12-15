#!/bin/sh
# Builds and runs tests/uefi-zedbsd-config-host-test.c against
# bootloader/uefi/zedbsd-config.c and bootloader/uefi/root-config.c.
#
#   sh tests/uefi-zedbsd-config-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/uefi-zedbsd-config.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT/include -I$ROOT -I$ROOT/bootloader/uefi"
$CC $FLAGS "$ROOT/bootloader/uefi/zedbsd-config.c" "$ROOT/bootloader/uefi/root-config.c" \
    "$ROOT/tests/uefi-zedbsd-config-host-test.c" -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 60 "$WORK/test" "$ROOT/docs/specs/kernel-boot-parameters.md" || { echo "test FAILED"; exit 1; }
