#!/bin/sh
# Builds and runs tests/amdrdna-vp9-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/amdrdna-vp9-host-test}
mkdir -p "$out" || exit 1
mkdir -p build/tmp || exit 1
export TMPDIR="$PWD/build/tmp"
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wdeclaration-after-statement \
    -DKERN_USER_ABI_LP64 -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -Iinclude -Isrc -I. -idirafter include/libc \
    tests/amdrdna-vp9-host-test.c \
    src/drivers/gpu/amdrdna/vcn-format.c \
    src/drivers/gpu/video/vp9-picture.c \
    src/drivers/gpu/video/vp9-tables.c \
    src/drivers/gpu/i915/vk/vk-codec.c \
    -o "$out/test" || { echo "amdrdna-vp9-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
