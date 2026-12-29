#!/bin/sh
# Builds and runs tests/i915-native-submit-budget-host-test.c with ASan and UBSan.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
out=${1:-build/tmp/i915-native-submit-budget-host-test}
mkdir -p "$out" || exit 1
export TMPDIR="$PWD/build/tmp"
${CC:-cc} -std=c11 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
    -Wall -Wextra -Werror -Wdeclaration-after-statement \
    -DKERN_USER_ABI_LP64 -DCONFIG_GPU_NATIVE_COMPUTE=1 \
    -Iinclude -Isrc -I. -idirafter include/libc \
    tests/i915-native-submit-budget-host-test.c \
    src/drivers/gpu/i915/vk/vk-native.c \
    src/drivers/gpu/i915/vk/vk-codec.c \
    src/drivers/gpu/i915/compiler/eu.c \
    -o "$out/test" || { echo "i915-native-submit-budget-host-test: FAIL (build)"; exit 1; }
ASAN_OPTIONS=detect_leaks=1 timeout 60 "$out/test"
