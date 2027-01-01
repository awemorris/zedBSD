#!/bin/sh
# Builds and runs tests/libopencl-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/libopencl-host-test}
mkdir -p "$out" || exit 1
export TMPDIR="$PWD/build/tmp"
inc="$out/inc"
mkdir -p "$inc" || exit 1
ln -sfn "$PWD/include/libc/CL" "$inc/CL"
ln -sfn "$PWD/include/libc/vulkan" "$inc/vulkan"
${CC:-cc} -std=c11 -D_POSIX_C_SOURCE=200809L -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wdeclaration-after-statement \
    -I"$inc" -Iinclude -Isrc -Iuserland/desktop/libopencl -I. \
    tests/libopencl-host-test.c \
    userland/desktop/libopencl/port/kern-runtime.c \
    userland/desktop/libopencl/front/ocl-module.c \
    userland/desktop/libopencl/front/ocl-pointer.c \
    userland/desktop/libopencl/front/ocl-lower.c \
    userland/desktop/libopencl/native/ocl-native.c \
    userland/desktop/libopencl/api/platform.c \
    userland/desktop/libopencl/api/device.c \
    userland/desktop/libopencl/api/context.c \
    userland/desktop/libopencl/api/memory.c \
    userland/desktop/libopencl/api/event.c \
    userland/desktop/libopencl/api/program.c \
    userland/desktop/libopencl/api/kernel.c \
    userland/desktop/libopencl/api/queue.c \
    userland/desktop/libopencl/api/enqueue.c \
    src/drivers/gpu/compiler/optimize.c \
    src/drivers/gpu/compiler/skip.c \
    src/drivers/gpu/compiler/spirv.c \
    src/drivers/gpu/i915/compiler/compile.c \
    src/drivers/gpu/i915/compiler/eu.c \
    src/drivers/gpu/ghci/compiler/gsi1-compile.c \
    src/drivers/gpu/ghci/compiler/gsi1-encode.c \
    src/drivers/gpu/ghci/compiler/gsi1-io.c \
    src/drivers/gpu/ghci/compiler/gsi1-memory.c \
    src/drivers/gpu/ghci/compiler/gsi1-texture.c \
    src/drivers/gpu/ghci/compiler/gsi1-image.c \
    src/drivers/gpu/ghci/compiler/gsi1-schedule.c \
    src/drivers/gpu/ghci/compiler/gsi1-spill.c \
    -lpthread -lm -o "$out/test" || { echo "libopencl-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
