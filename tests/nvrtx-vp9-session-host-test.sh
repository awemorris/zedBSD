#!/bin/sh
# Builds and runs tests/nvrtx-vp9-session-host-test.c with ASan and UBSan: nvrtx's Vulkan video code for VP9 over
# a faked node, memory, log and decoder.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# usage: sh tests/nvrtx-vp9-session-host-test.sh [directory for the binary]
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/nvrtx-vp9-session-host-test}
mkdir -p "$out/client-headers" || exit 1
[ -e "$out/client-headers/vulkan" ] || ln -s "$PWD/include/libc/vulkan" "$out/client-headers/vulkan" || exit 1
export TMPDIR="$PWD/build/tmp"
src=src/drivers/gpu/nvrtx
# The test includes vk-video.c, whose unused parts for other codecs are dropped with their calls.
timeout 300 ${CC:-cc} -std=gnu11 -D_POSIX_C_SOURCE=200809L -O1 -g -fsanitize=address,undefined \
    -fno-sanitize=alignment -fno-sanitize-recover=all -include time.h \
    -Wall -Wextra -Werror -Wno-unused-parameter \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -DKERN_USER_ABI_LP64 \
    -I"$out/client-headers" -Iinclude -Isrc -I. -I"$src" -I"$src/vk" \
    tests/nvrtx-vp9-session-host-test.c \
    "$src/vk/vk-video-vp9.c" \
    "$src/vk/vk-video-h264.c" \
    "$src/vk/vk-video-h265.c" \
    "$src/vk/vk-object.c" \
    "$src/vk/vk-reply.c" \
    "$src/nvdec.c" \
    "$src/nvdec-vp9.c" \
    "$src/nvdec-records.c" \
    "$src/wire.c" \
    src/drivers/gpu/video/vp9-picture.c \
    src/drivers/gpu/video/vp9-tables.c \
    src/drivers/gpu/video/vp9-entropy.c \
    src/drivers/gpu/i915/vk/vk-codec.c \
    -o "$out/test" || { echo "nvrtx-vp9-session-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 120 "$out/test"
