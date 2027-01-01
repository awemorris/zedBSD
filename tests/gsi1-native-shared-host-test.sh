#!/bin/sh
# Builds and runs tests/gsi1-native-shared-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/gsi1-native-shared-host-test}
mkdir -p "$out" || exit 1
export TMPDIR="$PWD/build/tmp"
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wdeclaration-after-statement \
    -Iinclude -Isrc -Iuserland/desktop/libopencl -I. \
    tests/gsi1-native-shared-host-test.c \
    userland/desktop/libopencl/port/kern-runtime.c \
    userland/desktop/libopencl/front/ocl-module.c \
    userland/desktop/libopencl/front/ocl-pointer.c \
    userland/desktop/libopencl/front/ocl-lower.c \
    userland/desktop/libopencl/native/ocl-native.c \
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
    -lm -o "$out/test" || { echo "gsi1-native-shared-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
