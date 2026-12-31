#!/bin/sh
# Builds and runs tests/nvrtx-vp9-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/nvrtx-vp9-host-test}
mkdir -p "$out/client-headers" || exit 1
[ -e "$out/client-headers/vulkan" ] || ln -s "$PWD/include/libc/vulkan" "$out/client-headers/vulkan" || exit 1
export TMPDIR="$PWD/build/tmp"
${CC:-cc} -std=gnu11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wdeclaration-after-statement \
    -DKERN_USER_ABI_LP64 \
    -I"$out/client-headers" -Iinclude -Isrc -I. \
    tests/nvrtx-vp9-host-test.c \
    src/drivers/gpu/nvrtx/nvdec-vp9.c \
    src/drivers/gpu/nvrtx/nvdec-records.c \
    src/drivers/gpu/nvrtx/wire.c \
    src/drivers/gpu/video/vp9-picture.c \
    src/drivers/gpu/video/vp9-tables.c \
    src/drivers/gpu/video/vp9-entropy.c \
    src/drivers/gpu/i915/vk/vk-codec.c \
    -o "$out/test" || { echo "nvrtx-vp9-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
