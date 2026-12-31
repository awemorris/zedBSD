#!/bin/sh
# Builds and runs tests/i915-vp9-session-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/i915-vp9-session-host-test}
mkdir -p "$out" build/tmp || exit 1
export TMPDIR="$PWD/build/tmp"
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wno-unused-function \
    -DKERN_USER_ABI_LP64 \
    -Iinclude -Isrc -I. -idirafter include/libc \
    tests/i915-vp9-session-host-test.c \
    src/drivers/gpu/video/vp9-hcp.c \
    src/drivers/gpu/video/vp9-picture.c \
    src/drivers/gpu/video/vp9-tables.c \
    src/drivers/gpu/i915/vk/vk-codec.c \
    src/drivers/gpu/i915/vk/vk-video-hcp.c \
    src/drivers/gpu/i915/vk/vk-video-h265.c \
    src/drivers/gpu/i915/vk/vk-video-mfx.c \
    src/drivers/gpu/i915/vk/vk-video-vdenc.c \
    src/drivers/gpu/i915/vk/vk-video-h264-tables.c \
    src/drivers/gpu/i915/vk/vk-batch.c \
    -o "$out/test" || { echo "i915-vp9-session-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
