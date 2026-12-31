#!/bin/sh
# Builds and runs tests/boot-start-screen-host-test.c against the rows of the
# loader's first screen (bootloader/common/start-screen.c) and the reading of
# the SMBIOS tables (bootloader/common/smbios.c), and what the UEFI loader reads
# of the machine (bootloader/uefi/machine-facts.c) against a fake firmware.
#
#   sh tests/boot-start-screen-host-test.sh [WORKDIR]
#
# Nothing is removed: without a WORKDIR a new directory is made under
# build/tmp each run, and its path is printed.  CC (default clang) builds it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-clang}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/boot-start-screen.XXXXXX")}
mkdir -p "$WORK"
echo "work directory: $WORK"
FLAGS="-std=c11 -fshort-wchar -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I$ROOT -I$ROOT/include -I$ROOT/bootloader/uefi"
COMMON=$ROOT/bootloader/common
$CC $FLAGS "$ROOT/tests/boot-start-screen-host-test.c" \
    "$COMMON/start-screen.c" "$COMMON/smbios.c" "$ROOT/bootloader/uefi/machine-facts.c" \
    -o "$WORK/test" || { echo "BUILD FAILED"; exit 1; }
timeout 600 "$WORK/test" || { echo "test FAILED"; exit 1; }
