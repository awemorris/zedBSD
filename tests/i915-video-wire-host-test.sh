#!/bin/sh
# Builds and runs tests/i915-video-wire-host-test.c with ASan and UBSan.
#
#   sh tests/i915-video-wire-host-test.sh [WORKDIR]
#
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/i915-video-wire-host-test}
mkdir -p "$out" build/tmp || exit 1
export TMPDIR="$PWD/build/tmp"
"${CC:-clang}" -std=gnu11 -O1 -g -Wall -Wextra -Werror -Wno-unused-function \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -DKERN_USER_ABI_LP64 -I. -Iinclude -Isrc -idirafter include/libc \
    tests/i915-video-wire-host-test.c \
    src/drivers/gpu/i915/vk/vk-codec.c \
    src/drivers/gpu/i915/vk/vk-video-h265.c \
    src/drivers/gpu/video/vp9-picture.c \
    -o "$out/test" || { echo "i915-video-wire: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
