#!/bin/sh
# Builds and runs tests/fat-times-host-test.c.
#
#   sh tests/fat-times-host-test.sh [WORKDIR] [FAT-C]
#
# FAT-C is the driver to test (default src/kern/fs/fat.c).  Nothing is removed:
# WORKDIR defaults to build/tmp/fat-times, and is made when absent.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/fat-times}
FAT=${2:-$ROOT/src/kern/fs/fat.c}
mkdir -p "$WORK"

RES=$(clang -print-resource-dir)
clang -std=gnu11 -O1 -g -Wall -Wextra -Werror -ffreestanding -nostdinc \
    -isystem "$RES/include" -DKERN_UAPI_NATIVE \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"$ROOT/include" -I"$ROOT/include/libc" -I"$ROOT/src" \
    "$ROOT/tests/fat-times-host-test.c" "$FAT" \
    -o "$WORK/fat-times-host-test"
timeout 60 "$WORK/fat-times-host-test"
