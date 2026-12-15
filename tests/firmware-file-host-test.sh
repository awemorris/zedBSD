#!/bin/sh
# Builds and runs tests/firmware-file-host-test.c.
#
#   sh tests/firmware-file-host-test.sh [WORKDIR] [FILE-C]
#
# FILE-C is the file.c to take the firmware tail from (default
# src/kern/vfs/file.c; a mutation passes a changed copy).  Nothing is
# removed: WORKDIR defaults to build/tmp/firmware-file-test, and is made
# when absent.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/firmware-file-test}
SOURCE=${2:-$ROOT/src/kern/vfs/file.c}
mkdir -p "$WORK"

# Cuts the tail of file.c that starts at the firmware file structure.
sed -n '/^ \* One firmware file open for reading\./,$p' "$SOURCE" | sed '1i /*' > "$WORK/firmware-tail.inc"

RES=$(clang -print-resource-dir)
clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$RES/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -ffunction-sections -fdata-sections \
    -DFIRMWARE_TEST_SOURCE=\"$WORK/firmware-tail.inc\" \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    "$ROOT/tests/firmware-file-host-test.c" -Wl,--gc-sections \
    -o "$WORK/firmware-file-host-test"
timeout 60 "$WORK/firmware-file-host-test"
